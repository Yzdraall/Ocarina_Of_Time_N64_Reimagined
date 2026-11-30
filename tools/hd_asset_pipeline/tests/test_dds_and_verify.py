"""Unit tests for DX10 DDS serialization, CLI end-to-end execution, manifest schema, and --verify."""

from __future__ import annotations

import io
import json
import pathlib
import struct
import zipfile

import numpy as np
from PIL import Image

from hd_asset_pipeline.cli import main as cli_main
from hd_asset_pipeline.dds_writer import (
    DXGI_FORMAT_R8G8B8A8_UNORM,
    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
    build_dx10_dds_bytes,
    extract_rgba8_mips,
    read_dds_info,
    write_dds,
)
from hd_asset_pipeline.o2r_reader import MAGIC_OBGI, MAGIC_OTEX, OTR_HEADER_SIZE
from hd_asset_pipeline.pbr import generate_normal_map_dx, generate_normal_mipchain_dx, generate_rgba_mipchain
from hd_asset_pipeline.texture_decoder import TextureType
from hd_asset_pipeline.upscaler import bleed_alpha_rgb
from hd_asset_pipeline.verifier import verify_overrides_dir


def _make_otr(magic: bytes, body: bytes) -> bytes:
    hdr = bytearray(OTR_HEADER_SIZE)
    hdr[4:8] = magic
    struct.pack_into("<IQ", hdr, 8, 0, 0x1122334455667788)
    return bytes(hdr) + body


def test_dds_dx10_roundtrip(tmp_path: pathlib.Path) -> None:
    base = np.zeros((16, 16, 4), dtype=np.uint8)
    base[4:12, 4:12] = [180, 90, 45, 255]
    mips = generate_rgba_mipchain(base, srgb=True)
    dds_p = tmp_path / "test_albedo.dds"
    fmt = write_dds(dds_p, mips, srgb=True, encoder="rgba8")
    assert fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB

    info = read_dds_info(dds_p, read_payload=True)
    assert info.width == 16 and info.height == 16
    assert info.mip_count == 5  # 16, 8, 4, 2, 1
    assert info.data_bytes == info.expected_data_bytes
    recovered = extract_rgba8_mips(info)
    assert len(recovered) == 5
    assert np.array_equal(recovered[0], base)


def test_cli_end_to_end_and_verifier_failure_checks(tmp_path: pathlib.Path) -> None:
    o2r_p = tmp_path / "oot.o2r"
    out_dir = tmp_path / "hd_overrides"

    stone_payload = bytes([160, 140, 130, 255]) * (16 * 16)
    flame_payload = bytes([255, 210, 40, 255]) * (16 * 16)
    hud_payload = bytes([255, 0, 0, 255]) * (16 * 16)
    bg_buf = io.BytesIO()
    Image.new("RGB", (320, 240), (70, 90, 130)).save(bg_buf, format="JPEG")

    with zipfile.ZipFile(o2r_p, "w") as zf:
        zf.writestr(
            "scenes/nonmq/HIDAN_scene/gWallStoneTex",
            _make_otr(MAGIC_OTEX, struct.pack("<IIII", int(TextureType.RGBA32), 16, 16, len(stone_payload)) + stone_payload),
        )
        zf.writestr(
            "objects/object_fire/gTorchFlameTex",
            _make_otr(MAGIC_OTEX, struct.pack("<IIII", int(TextureType.RGBA32), 16, 16, len(flame_payload)) + flame_payload),
        )
        zf.writestr(
            "textures/icon_item_static/gHeartHudTex",
            _make_otr(MAGIC_OTEX, struct.pack("<IIII", int(TextureType.RGBA32), 16, 16, len(hud_payload)) + hud_payload),
        )
        zf.writestr(
            "scenes/shared/market_alley_scene/market_alley_room_0Background_0001",
            _make_otr(MAGIC_OBGI, struct.pack("<I", len(bg_buf.getvalue())) + bg_buf.getvalue()),
        )

    rc = cli_main(
        [
            "--preset",
            "all",
            "--scale",
            "4",
            "--encoder",
            "rgba8",
            "--oot-o2r",
            str(o2r_p),
            "--output-dir",
            str(out_dir),
            "--verify",
        ]
    )
    assert rc == 0

    manifest = json.loads((out_dir / "manifest.json").read_text(encoding="utf-8"))
    assert manifest["schema_version"] == 1
    assert manifest["generator"] == "hd_asset_pipeline"
    assert manifest["normal_convention"] == "directx_y_down"
    assert "textures/icon_item_static/gHeartHudTex" not in manifest["entries"]

    stone_entry = manifest["entries"]["scenes/nonmq/HIDAN_scene/gWallStoneTex"]
    assert stone_entry["category"] == "stone"
    assert "emissive" not in stone_entry

    flame_entry = manifest["entries"]["objects/object_fire/gTorchFlameTex"]
    assert flame_entry["category"] == "emissive"
    assert "emissive" in flame_entry

    bg_entry = manifest["entries"]["scenes/shared/market_alley_scene/market_alley_room_0Background_0001"]
    assert bg_entry["category"] == "bgjpeg"
    bg_info = read_dds_info(out_dir / bg_entry["albedo"])
    assert (bg_info.width, bg_info.height) == (1280, 960)

    # Corrupt normal map vector length intentionally and confirm verifier catches it
    bad_nrm_path = out_dir / stone_entry["normal"]
    bad_mip = np.full((64, 64, 4), 128, dtype=np.uint8)  # (0, 0, ~0) -> zero-length vector!
    bad_mip[:, :, 3] = 255
    bad_mips = generate_normal_mipchain_dx(generate_normal_map_dx(np.full((64, 64, 4), 120, dtype=np.uint8), 1.0))
    bad_mips[0] = bad_mip
    bad_nrm_path.write_bytes(build_dx10_dds_bytes(bad_mips, srgb=False))
    rep = verify_overrides_dir(out_dir)
    assert not rep.ok
    assert any("non-unit normals" in e or "mean Z" in e for e in rep.errors)

    # Verify default --scale auto picks 2x in RGBA8 fallback mode (640x480 for BgJpeg)
    out_auto = tmp_path / "hd_overrides_auto"
    rc_auto = cli_main(
        [
            "--preset",
            "all",
            "--encoder",
            "rgba8",
            "--oot-o2r",
            str(o2r_p),
            "--output-dir",
            str(out_auto),
            "--verify",
        ]
    )
    assert rc_auto == 0
    manifest_auto = json.loads((out_auto / "manifest.json").read_text(encoding="utf-8"))
    bg_auto = read_dds_info(out_auto / manifest_auto["entries"]["scenes/shared/market_alley_scene/market_alley_room_0Background_0001"]["albedo"])
    assert (bg_auto.width, bg_auto.height) == (640, 480)


def test_verify_black_outline_vs_unbled_border(tmp_path: pathlib.Path) -> None:
    """Black opaque outlines with bright interiors must pass after bleeding; unbled colored sprites must fail."""
    out_dir = tmp_path / "hd_outline_check"
    (out_dir / "textures").mkdir(parents=True)

    # 1. White core surrounded by a genuine black opaque outline ([0,0,0,255]) bordering alpha=0
    outlined = np.zeros((16, 16, 4), dtype=np.uint8)
    outlined[3:13, 3:13] = [0, 0, 0, 255]
    outlined[5:11, 5:11] = [255, 255, 255, 255]
    outlined_bled = bleed_alpha_rgb(outlined)

    nrm_bytes = build_dx10_dds_bytes(generate_normal_mipchain_dx(generate_normal_map_dx(outlined_bled, 1.0)), srgb=False)
    orm_bytes = build_dx10_dds_bytes(
        generate_rgba_mipchain(np.full((16, 16, 4), [180, 0, 255, 255], dtype=np.uint8)), srgb=False
    )

    (out_dir / "textures/outlined.dds").write_bytes(build_dx10_dds_bytes(generate_rgba_mipchain(outlined_bled), srgb=True))
    (out_dir / "textures/outlined_nrm.dds").write_bytes(nrm_bytes)
    (out_dir / "textures/outlined_rgh.dds").write_bytes(orm_bytes)

    manifest = {
        "schema_version": 1,
        "generator": "hd_asset_pipeline",
        "normal_convention": "directx_y_down",
        "entries": {
            "objects/object_zf/object_zf_Tex_0003C0": {
                "category": "character",
                "albedo": "textures/outlined.dds",
                "normal": "textures/outlined_nrm.dds",
                "roughness": "textures/outlined_rgh.dds",
            }
        },
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    assert verify_overrides_dir(out_dir).ok

    # 2. Unbled colored sprite (alpha=0 border left at [0,0,0] while opaque edge is bright orange) must fail
    unbled = np.zeros((16, 16, 4), dtype=np.uint8)
    unbled[4:12, 4:12] = [220, 140, 40, 255]
    (out_dir / "textures/unbled.dds").write_bytes(build_dx10_dds_bytes(generate_rgba_mipchain(unbled), srgb=True))
    manifest["entries"]["objects/test/unbled"] = {
        "category": "character",
        "albedo": "textures/unbled.dds",
        "normal": "textures/outlined_nrm.dds",
        "roughness": "textures/outlined_rgh.dds",
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    rep = verify_overrides_dir(out_dir)
    assert not rep.ok
    assert any("unbled zero RGB border" in e for e in rep.errors)
