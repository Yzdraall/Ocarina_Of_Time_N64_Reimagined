"""Verification suite for manifest.json schema and generated DX10 DDS override packs."""

from __future__ import annotations

import dataclasses
import json
import pathlib
from typing import List, Tuple

import numpy as np

from .classifier import CATEGORIES
from .dds_writer import (
    D3D11_RESOURCE_DIMENSION_TEXTURE2D,
    DXGI_FORMAT_BC7_UNORM,
    DXGI_FORMAT_BC7_UNORM_SRGB,
    DXGI_FORMAT_R8G8B8A8_UNORM,
    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
    expected_mip_count,
    extract_rgba8_mips,
    read_dds_info,
)


@dataclasses.dataclass
class VerificationReport:
    manifest_entries: int = 0
    dds_checked: int = 0
    errors: List[str] = dataclasses.field(default_factory=list)

    @property
    def ok(self) -> bool:
        return len(self.errors) == 0


def is_power_of_two(n: int) -> bool:
    return n > 0 and (n & (n - 1)) == 0


def verify_overrides_dir(output_dir: pathlib.Path, max_errors: int = 50) -> VerificationReport:
    """Validate manifest.json and every referenced DDS file in output_dir."""
    report = VerificationReport()
    manifest_path = output_dir / "manifest.json"
    if not manifest_path.is_file():
        report.errors.append(f"Missing manifest.json at {manifest_path}")
        return report

    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except Exception as exc:
        report.errors.append(f"Invalid JSON in manifest.json: {exc}")
        return report

    if manifest.get("schema_version") != 1:
        report.errors.append(f"Unexpected schema_version={manifest.get('schema_version')!r} (expected 1)")
    if manifest.get("generator") != "hd_asset_pipeline":
        report.errors.append(f"Unexpected generator={manifest.get('generator')!r}")
    if manifest.get("normal_convention") != "directx_y_down":
        report.errors.append(f"Unexpected normal_convention={manifest.get('normal_convention')!r}")

    entries = manifest.get("entries")
    if not isinstance(entries, dict) or not entries:
        report.errors.append("manifest.json 'entries' must be a non-empty object")
        return report

    report.manifest_entries = len(entries)

    for res_path, entry in entries.items():
        if len(report.errors) >= max_errors:
            break
        if not isinstance(entry, dict):
            report.errors.append(f"Entry '{res_path}' is not an object")
            continue

        cat = entry.get("category")
        if cat not in CATEGORIES:
            report.errors.append(f"Entry '{res_path}' has invalid category {cat!r}")

        is_bgjpeg = cat == "bgjpeg"
        required_slots = (("albedo", True), ("normal", False), ("roughness", False))
        optional_slots = (("emissive", True),) if "emissive" in entry else ()

        base_dims: Tuple[int, int] | None = None
        for slot, expect_srgb in (*required_slots, *optional_slots):
            rel = entry.get(slot)
            if not isinstance(rel, str) or not rel:
                report.errors.append(f"Entry '{res_path}' missing relative path for '{slot}'")
                continue
            dds_path = output_dir / rel
            if not dds_path.is_file():
                report.errors.append(f"Entry '{res_path}' missing DDS file: {rel}")
                continue

            errs = _verify_single_dds(dds_path, slot, expect_srgb, is_bgjpeg, res_path)
            if errs:
                report.errors.extend(errs)
            else:
                info = read_dds_info(dds_path, read_payload=False)
                if base_dims is None:
                    base_dims = (info.width, info.height)
                elif (info.width, info.height) != base_dims:
                    report.errors.append(
                        f"Entry '{res_path}' dimension mismatch on '{slot}': {(info.width, info.height)} vs {base_dims}"
                    )
            report.dds_checked += 1

    return report


def _verify_single_dds(
    dds_path: pathlib.Path,
    slot: str,
    expect_srgb: bool,
    is_bgjpeg: bool,
    res_path: str,
) -> List[str]:
    errs: List[str] = []
    try:
        info = read_dds_info(dds_path, read_payload=True)
    except Exception as exc:
        return [f"{res_path} [{slot}]: {exc}"]

    allowed_fmts = (
        (DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
        if expect_srgb
        else (DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM)
    )
    if info.dxgi_format not in allowed_fmts:
        errs.append(f"{res_path} [{slot}]: unexpected DXGI_FORMAT={info.dxgi_format} (expected {allowed_fmts})")

    if info.resource_dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D or info.array_size != 1:
        errs.append(f"{res_path} [{slot}]: invalid DX10 Texture2D metadata")

    # Strict POT check for 3D textures; 4:3 mod-4 check for BgJpeg pre-rendered scenes
    if is_bgjpeg:
        valid_bg = (
            (is_power_of_two(info.width) and is_power_of_two(info.height))
            or (info.width % 4 == 0 and info.height % 4 == 0 and info.width * 3 == info.height * 4)
        )
        if not valid_bg:
            errs.append(f"{res_path} [{slot}]: BgJpeg invalid size {info.width}x{info.height}")
    else:
        if not (is_power_of_two(info.width) and is_power_of_two(info.height)):
            errs.append(f"{res_path} [{slot}]: non-POT size {info.width}x{info.height}")

    want_mips = expected_mip_count(info.width, info.height)
    if info.mip_count != want_mips:
        errs.append(f"{res_path} [{slot}]: mip_count={info.mip_count} != expected {want_mips}")

    if info.data_bytes != info.expected_data_bytes:
        errs.append(
            f"{res_path} [{slot}]: payload size {info.data_bytes} bytes != expected {info.expected_data_bytes}"
        )

    if errs:
        return errs

    # Deep pixel inspection on uncompressed RGBA8 DDS outputs
    if info.dxgi_format in (DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB):
        mips = extract_rgba8_mips(info)
        if slot == "normal":
            for lvl, mip in enumerate(mips):
                vec = (mip[:, :, :3].astype(np.float32) / 255.0) * 2.0 - 1.0
                norms = np.sqrt(np.sum(vec * vec, axis=2))
                min_n, max_n = float(norms.min()), float(norms.max())
                if min_n < 0.85 or max_n > 1.15:
                    errs.append(
                        f"{res_path} [normal mip {lvl}]: non-unit normals (norm range [{min_n:.3f}, {max_n:.3f}])"
                    )
                    break
                if float(vec[:, :, 2].mean()) <= 0.0:
                    errs.append(f"{res_path} [normal mip {lvl}]: mean Z <= 0 (broken tangent orientation)")
                    break
        elif slot == "albedo":
            mip0 = mips[0]
            alpha = mip0[:, :, 3]
            if not np.any(alpha > 0) and mip0.shape[0] >= 4:
                # Note: completely transparent source masks should stay rare, warn only if RGB also corrupt
                pass
            else:
                opaque = alpha > 128
                trans = alpha == 0
                if np.any(opaque) and np.any(trans):
                    # Verify transparent border pixels didn't drop to unbled zero RGB when adjacent opaque edge is colored
                    border = np.zeros_like(trans)
                    border[1:, :] |= opaque[:-1, :]
                    border[:-1, :] |= opaque[1:, :]
                    border[:, 1:] |= opaque[:, :-1]
                    border[:, :-1] |= opaque[:, 1:]
                    border &= trans

                    adj_opaque = np.zeros_like(opaque)
                    adj_opaque[1:, :] |= trans[:-1, :]
                    adj_opaque[:-1, :] |= trans[1:, :]
                    adj_opaque[:, 1:] |= trans[:, :-1]
                    adj_opaque[:, :-1] |= trans[:, 1:]
                    adj_opaque &= opaque

                    if np.any(border) and np.any(adj_opaque):
                        adj_edge_luma = float(mip0[:, :, :3][adj_opaque].mean())
                        if adj_edge_luma > 24.0 and float(mip0[:, :, :3][border].max()) == 0.0:
                            errs.append(f"{res_path} [albedo]: unbled zero RGB border adjacent to opaque pixels")
        elif slot == "roughness":
            mip0 = mips[0]
            if int(mip0[:, :, 3].min()) < 250:
                errs.append(f"{res_path} [roughness]: unexpected alpha < 250 in ORM map")

    return errs
