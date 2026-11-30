"""CLI orchestrator for tools/hd_asset_pipeline (python -m hd_asset_pipeline)."""

from __future__ import annotations

import argparse
import collections
import concurrent.futures
import dataclasses
import io
import json
import os
import pathlib
import sys
import time
from typing import Dict, List, Optional, Set, Tuple

import numpy as np
from PIL import Image

from .classifier import classify_resource, is_bgjpeg_resource, should_exclude_hud_or_non_texture
from .dds_writer import find_texconv, write_dds
from .o2r_reader import O2rRepository
from .pbr import synthesize_pbr_set
from .texture_decoder import TextureType, decode_obgi_jpeg, decode_otex_rgba8
from .upscaler import compute_target_size, upscale_rgba
from .verifier import verify_overrides_dir


@dataclasses.dataclass(frozen=True)
class WorkItem:
    resource_path: str
    is_obgi: bool
    is_mod_image: bool
    tlut_path: Optional[str]


def _default_repo_root() -> pathlib.Path:
    return pathlib.Path(__file__).resolve().parents[2]


def _build_parser() -> argparse.ArgumentParser:
    root = _default_repo_root()
    p = argparse.ArgumentParser(
        prog="python -m hd_asset_pipeline",
        description="Offline PBR/HD material generator from OoT O2R archives to D3D11 DX10 DDS overrides.",
    )
    p.add_argument("--preset", choices=("scenes6", "all"), default="scenes6", help="Target resource subset.")
    p.add_argument(
        "--scale",
        choices=("auto", "2", "4"),
        default="auto",
        help="Upscale multiplier (auto: 4x with BC7, 2x with RGBA8 fallback to stay <300 MB on scenes6).",
    )
    p.add_argument("--max-dim", type=int, default=1024, help="Max texture width/height for 3D textures.")
    p.add_argument(
        "--encoder",
        choices=("auto", "bc7", "rgba8"),
        default="auto",
        help="DDS encoding backend (auto uses texconv BC7 if found, else RGBA8 mipmapped DX10 fallback).",
    )
    p.add_argument("--texconv", type=pathlib.Path, default=None, help="Optional explicit path to texconv.exe.")
    p.add_argument(
        "--upscaler",
        choices=("auto", "classical", "onnx"),
        default="auto",
        help="Upscaler backend (classical OpenCV Lanczos/bilateral CPU or optional ONNX model).",
    )
    p.add_argument("--onnx-model", type=pathlib.Path, default=None, help="Optional super-resolution .onnx model path.")
    p.add_argument("--oot-o2r", type=pathlib.Path, default=root / "runtime_assets" / "oot.o2r")
    p.add_argument("--mods-dir", type=pathlib.Path, default=root / "runtime_assets" / "mods")
    p.add_argument("--output-dir", type=pathlib.Path, default=root / "runtime_assets" / "hd_overrides")
    p.add_argument(
        "--workers",
        type=int,
        default=1,
        help="Worker count (default 1, capped at 2 to preserve RAM/CPU during parallel builds).",
    )
    p.add_argument("--limit", type=int, default=0, help="Optional cap on processed textures (0 = unlimited).")
    p.add_argument("--dry-run", action="store_true", help="Inspect archive, classify and print plan without writing files.")
    p.add_argument("--verify", action="store_true", help="Verify generated manifest.json and DDS files in --output-dir.")
    return p


def _collect_tlut_set(repo: O2rRepository) -> Set[str]:
    tluts: Set[str] = set()
    for vals in repo.ci_to_tluts.values():
        tluts.update(vals)
    return tluts


def plan_work_items(repo: O2rRepository, preset: str, limit: int = 0) -> Tuple[List[WorkItem], Dict[str, int]]:
    """Filter O2R archive entries into clean, HUD-free WorkItems."""
    stats: Dict[str, int] = collections.Counter()
    tlut_set = _collect_tlut_set(repo)

    if preset == "scenes6":
        candidates = sorted(repo.collect_scenes6_resources())
    else:
        candidates = sorted(set(repo.textures.keys()) | set(repo.backgrounds.keys()) | set(repo.raw_image_mods.keys()))

    items: List[WorkItem] = []
    for path in candidates:
        stats["candidates"] += 1
        is_obgi = path in repo.backgrounds
        is_mod = path in repo.raw_image_mods

        if should_exclude_hud_or_non_texture(path, is_tlut=(path in tlut_set)):
            stats["excluded_hud_or_tlut"] += 1
            continue

        tlut_path: Optional[str] = None
        if not is_obgi and not is_mod:
            tex = repo.textures.get(path)
            if tex is None:
                stats["skipped_missing"] += 1
                continue
            if tex.tex_type in (TextureType.CI4, TextureType.CI8):
                cands = repo.ci_to_tluts.get(path)
                if not cands:
                    stats["skipped_unpaired_ci"] += 1
                    continue
                tlut_path = cands[0]

        items.append(WorkItem(path, is_obgi=is_obgi, is_mod_image=is_mod, tlut_path=tlut_path))
        if limit > 0 and len(items) >= limit:
            break

    stats["selected"] = len(items)
    return items, dict(stats)


def _decode_item(repo: O2rRepository, item: WorkItem) -> np.ndarray:
    if item.is_obgi:
        return decode_obgi_jpeg(repo.backgrounds[item.resource_path], item.resource_path)
    if item.is_mod_image:
        with Image.open(io.BytesIO(repo.raw_image_mods[item.resource_path])) as img:
            return np.array(img.convert("RGBA"), dtype=np.uint8)
    tex = repo.textures[item.resource_path]
    tlut = repo.textures[item.tlut_path] if item.tlut_path else None
    return decode_otex_rgba8(tex, tlut=tlut)


def _process_one(
    repo: O2rRepository,
    item: WorkItem,
    output_dir: pathlib.Path,
    scale: int,
    max_dim: int,
    encoder: str,
    texconv_path: Optional[pathlib.Path],
    upscaler_mode: str,
    onnx_model: Optional[pathlib.Path],
) -> Tuple[str, Dict[str, str], int]:
    rgba_src = _decode_item(repo, item)
    profile = classify_resource(item.resource_path, rgba=rgba_src, is_obgi=item.is_obgi)
    is_bg = profile.category == "bgjpeg"
    rgba_hd = upscale_rgba(
        rgba_src,
        scale=scale,
        is_bgjpeg=is_bg,
        upscaler_mode=upscaler_mode,
        onnx_model_path=onnx_model,
        max_dim=max_dim,
    )
    pbr = synthesize_pbr_set(rgba_hd, profile)

    rel_prefix = f"dds/{item.resource_path}"
    albedo_rel = f"{rel_prefix}_albedo.dds"
    nrm_rel = f"{rel_prefix}_nrm.dds"
    rgh_rel = f"{rel_prefix}_rgh.dds"

    fmt_albedo = write_dds(output_dir / albedo_rel, pbr.albedo_mips, srgb=True, encoder=encoder, texconv_path=texconv_path)
    write_dds(output_dir / nrm_rel, pbr.normal_mips, srgb=False, encoder=encoder, texconv_path=texconv_path)
    write_dds(output_dir / rgh_rel, pbr.roughness_mips, srgb=False, encoder=encoder, texconv_path=texconv_path)

    entry: Dict[str, str] = {
        "category": profile.category,
        "albedo": albedo_rel,
        "normal": nrm_rel,
        "roughness": rgh_rel,
    }
    if pbr.emissive_mips is not None:
        emi_rel = f"{rel_prefix}_emi.dds"
        write_dds(output_dir / emi_rel, pbr.emissive_mips, srgb=True, encoder=encoder, texconv_path=texconv_path)
        entry["emissive"] = emi_rel

    return item.resource_path, entry, fmt_albedo


def main(argv: Optional[List[str]] = None) -> int:
    parser = _build_parser()
    raw_argv = list(argv) if argv is not None else sys.argv[1:]
    args = parser.parse_args(raw_argv)

    has_gen_flag = any(
        tok.startswith(prefix)
        for tok in raw_argv
        for prefix in ("--preset", "--scale", "--limit", "--oot-o2r")
    )
    if args.verify and not args.dry_run and not has_gen_flag:
        report = verify_overrides_dir(args.output_dir)
        print(f"[verify] manifest_entries={report.manifest_entries} dds_checked={report.dds_checked} errors={len(report.errors)}")
        for err in report.errors[:25]:
            print(f"  ERROR: {err}", file=sys.stderr)
        return 0 if report.ok else 1

    if not args.oot_o2r.is_file():
        print(f"ERROR: Missing base archive '{args.oot_o2r}'", file=sys.stderr)
        return 2

    t0 = time.perf_counter()
    repo = O2rRepository.open_archives(args.oot_o2r, args.mods_dir)
    items, stats = plan_work_items(repo, preset=args.preset, limit=args.limit)

    tc = find_texconv(args.texconv)
    use_bc7 = (args.encoder in ("auto", "bc7")) and (tc is not None)
    enc_label = "BC7 (texconv.exe)" if use_bc7 else "RGBA8 DX10 (mipmapped fallback)"
    if args.encoder == "bc7" and tc is None:
        print("ERROR: --encoder bc7 requested but texconv.exe was not found.", file=sys.stderr)
        return 2

    resolved_scale = (4 if use_bc7 else 2) if args.scale == "auto" else int(args.scale)
    workers = max(1, min(args.workers, 2))
    if args.workers > 2:
        print(f"[hd_asset_pipeline] clamping --workers from {args.workers} to {workers} for parallel build safety")

    print(
        f"[hd_asset_pipeline] preset={args.preset} scale={resolved_scale}x max_dim={args.max_dim} workers={workers} "
        f"encoder={enc_label} selected={len(items)} excluded_hud_tlut={stats.get('excluded_hud_or_tlut', 0)}"
    )

    if args.dry_run:
        cat_counts: Dict[str, int] = collections.Counter()
        est_bytes = 0
        for item in items:
            if item.is_obgi:
                sw, sh = 320, 240
                cat = "bgjpeg"
                prof = classify_resource(item.resource_path, is_obgi=True)
            elif item.is_mod_image:
                prof = classify_resource(item.resource_path, is_obgi=False)
                sw, sh = 64, 64
                cat = prof.category
            else:
                t = repo.textures[item.resource_path]
                sw, sh = t.width, t.height
                prof = classify_resource(item.resource_path, is_obgi=is_bgjpeg_resource(item.resource_path))
                cat = prof.category
            cat_counts[cat] += 1
            dw, dh = compute_target_size(sw, sh, resolved_scale, is_bgjpeg=(cat == "bgjpeg"), max_dim=args.max_dim)
            # Estimate 3 maps + mipmaps (x4/3) x 4 Bpp RGBA8 or 1 Bpp BC7
            bpp = 1 if use_bc7 else 4
            maps = 4 if prof.allow_emissive else 3
            est_bytes += int(dw * dh * 1.333 * bpp * maps) + maps * 148
        print(f"[dry-run] categories: {dict(sorted(cat_counts.items()))}")
        print(f"[dry-run] estimated output size: {est_bytes / (1024 * 1024):.1f} MiB (skipping disk write)")
        return 0

    needed_paths: Set[str] = {it.resource_path for it in items}
    for it in items:
        if it.tlut_path:
            needed_paths.add(it.tlut_path)
    repo.prune_for_items(needed_paths)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    entries: Dict[str, Dict[str, str]] = {}
    cat_counts = collections.Counter()
    emissive_count = 0
    seen_formats: Set[int] = set()

    if workers == 1:
        for item in items:
            res_path, entry, fmt = _process_one(
                repo,
                item,
                args.output_dir,
                resolved_scale,
                args.max_dim,
                args.encoder,
                tc,
                args.upscaler,
                args.onnx_model,
            )
            entries[res_path] = entry
            cat_counts[entry["category"]] += 1
            seen_formats.add(fmt)
            if "emissive" in entry:
                emissive_count += 1
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
            futs = [
                pool.submit(
                    _process_one,
                    repo,
                    item,
                    args.output_dir,
                    resolved_scale,
                    args.max_dim,
                    args.encoder,
                    tc,
                    args.upscaler,
                    args.onnx_model,
                )
                for item in items
            ]
            for fut in concurrent.futures.as_completed(futs):
                res_path, entry, fmt = fut.result()
                entries[res_path] = entry
                cat_counts[entry["category"]] += 1
                seen_formats.add(fmt)
                if "emissive" in entry:
                    emissive_count += 1

    ordered_entries = {k: entries[k] for k in sorted(entries.keys())}
    manifest = {
        "schema_version": 1,
        "generator": "hd_asset_pipeline",
        "normal_convention": "directx_y_down",
        "entries": ordered_entries,
    }
    manifest_path = args.output_dir / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    elapsed = time.perf_counter() - t0
    print(
        f"[hd_asset_pipeline] wrote {len(ordered_entries)} material sets (emissive={emissive_count}) "
        f"in {elapsed:.2f}s -> {manifest_path}"
    )
    print(f"[hd_asset_pipeline] categories: {dict(sorted(cat_counts.items()))} dxgi_albedo={sorted(seen_formats)}")

    if args.verify:
        report = verify_overrides_dir(args.output_dir)
        print(f"[verify] manifest_entries={report.manifest_entries} dds_checked={report.dds_checked} errors={len(report.errors)}")
        for err in report.errors[:25]:
            print(f"  ERROR: {err}", file=sys.stderr)
        return 0 if report.ok else 1

    return 0
