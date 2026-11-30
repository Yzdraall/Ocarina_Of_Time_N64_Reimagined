"""Unit tests for Shipwright CRC64, O2R header/OTEX/OBGI/TLDO/MORO readers, and N64 texture decoders."""

from __future__ import annotations

import io
import pathlib
import struct
import zipfile

import numpy as np
from PIL import Image

from hd_asset_pipeline.o2r_reader import (
    CMD_END_MARKER,
    CMD_SET_OBJECT_LIST,
    CMD_SET_ROOM_LIST,
    MAGIC_MORO,
    MAGIC_OBGI,
    MAGIC_OTEX,
    MAGIC_TLDO,
    OTR_HEADER_SIZE,
    O2rRepository,
    crc64_str,
    normalize_resource_path,
)
from hd_asset_pipeline.texture_decoder import (
    TEX_FLAG_LOAD_AS_IMG,
    OtexHeader,
    TextureType,
    decode_obgi_jpeg,
    decode_otex_rgba8,
)


def _otr_blob(magic: bytes, version: int, body: bytes, endian: int = 0) -> bytes:
    hdr = bytearray(OTR_HEADER_SIZE)
    hdr[0] = endian
    hdr[4:8] = magic
    end_ch = "<" if endian == 0 else ">"
    struct.pack_into(f"{end_ch}IQ", hdr, 8, version, 0xDEADBEEFDEADBEEF)
    return bytes(hdr) + body


def _otex_v0(tex_type: TextureType, w: int, h: int, payload: bytes) -> bytes:
    body = struct.pack("<IIII", int(tex_type), w, h, len(payload)) + payload
    return _otr_blob(MAGIC_OTEX, 0, body)


def _otex_v1(tex_type: TextureType, w: int, h: int, flags: int, payload: bytes) -> bytes:
    body = struct.pack("<IIIIffI", int(tex_type), w, h, flags, 1.0, 1.0, len(payload)) + payload
    return _otr_blob(MAGIC_OTEX, 1, body)


def _make_g_set_timg_hash(path: str) -> bytes:
    h64 = crc64_str(path)
    w0 = 0x20 << 24
    hi = (h64 >> 32) & 0xFFFFFFFF
    lo = h64 & 0xFFFFFFFF
    return struct.pack("<IIII", w0, 0, hi, lo)


def _make_g_dl_hash(path: str, branch: int = 0) -> bytes:
    h64 = crc64_str(path)
    w0 = (0x31 << 24) | ((branch & 0xFF) << 16)
    hi = (h64 >> 32) & 0xFFFFFFFF
    lo = h64 & 0xFFFFFFFF
    return struct.pack("<IIII", w0, 0, hi, lo)


def test_crc64_matches_shipwright() -> None:
    # Exact hashes verified against libultraship's StrHash64.cpp::CRC64 on real OoT paths
    assert crc64_str("scenes/nonmq/HIDAN_scene/HIDAN_room_0Tex_005CF0") == 0xBC4954036C84DEA5
    assert crc64_str("scenes/nonmq/HIDAN_scene/HIDAN_sceneTLUT_018990") == 0x737B45EC44AFB4FB
    assert normalize_resource_path("/__OTR__alt/scenes\\shared/a.tex") == "scenes/shared/a.tex"


def test_decode_all_n64_formats() -> None:
    # RGBA32
    raw32 = bytes([10, 20, 30, 255, 200, 100, 50, 128])
    arr32 = decode_otex_rgba8(OtexHeader("a", TextureType.RGBA32, 2, 1, 0, 1.0, 1.0, raw32))
    assert arr32.shape == (1, 2, 4)
    assert tuple(arr32[0, 1]) == (200, 100, 50, 128)

    # RGBA16 RGB5A1: pixel0 = full red (0xF801), pixel1 = transparent green (0x07C0)
    raw16 = struct.pack(">HH", 0xF801, 0x07C0)
    arr16 = decode_otex_rgba8(OtexHeader("b", TextureType.RGBA16, 2, 1, 0, 1.0, 1.0, raw16))
    assert tuple(arr16[0, 0]) == (255, 0, 0, 255)
    assert tuple(arr16[0, 1]) == (0, 255, 0, 0)

    # CI4 + TLUT
    tlut_payload = struct.pack(">HH", 0x003F, 0xFFC1) + b"\x00" * 28  # idx0=blue opaque, idx1=yellow opaque (11111 11111 00000 1)
    tlut = OtexHeader("tlut", TextureType.RGBA16, 4, 4, 0, 1.0, 1.0, tlut_payload)
    ci4 = OtexHeader("ci4", TextureType.CI4, 2, 1, 0, 1.0, 1.0, bytes([0x01]))
    arr_ci4 = decode_otex_rgba8(ci4, tlut=tlut)
    assert tuple(arr_ci4[0, 0]) == (0, 0, 255, 255)
    assert tuple(arr_ci4[0, 1]) == (255, 255, 0, 255)

    # CI8 + TLUT
    tlut8_payload = struct.pack(">HH", 0xF801, 0x07C1) + b"\x00" * (254 * 2)
    tlut8 = OtexHeader("tlut8", TextureType.RGBA16, 16, 16, 0, 1.0, 1.0, tlut8_payload)
    ci8 = OtexHeader("ci8", TextureType.CI8, 2, 1, 0, 1.0, 1.0, bytes([0, 1]))
    arr_ci8 = decode_otex_rgba8(ci8, tlut=tlut8)
    assert tuple(arr_ci8[0, 0]) == (255, 0, 0, 255)
    assert tuple(arr_ci8[0, 1]) == (0, 255, 0, 255)

    # I4 & I8
    arr_i4 = decode_otex_rgba8(OtexHeader("i4", TextureType.I4, 2, 1, 0, 1.0, 1.0, bytes([0xF0])))
    assert tuple(arr_i4[0, 0]) == (255, 255, 255, 255)
    assert tuple(arr_i4[0, 1]) == (0, 0, 0, 0)
    arr_i8 = decode_otex_rgba8(OtexHeader("i8", TextureType.I8, 2, 1, 0, 1.0, 1.0, bytes([128, 255])))
    assert tuple(arr_i8[0, 0]) == (128, 128, 128, 128)

    # IA4, IA8, IA16
    arr_ia4 = decode_otex_rgba8(OtexHeader("ia4", TextureType.IA4, 2, 1, 0, 1.0, 1.0, bytes([0xF0])))  # (7,1), (0,0)
    assert tuple(arr_ia4[0, 0]) == (255, 255, 255, 255)
    assert tuple(arr_ia4[0, 1]) == (0, 0, 0, 0)
    arr_ia8 = decode_otex_rgba8(OtexHeader("ia8", TextureType.IA8, 1, 1, 0, 1.0, 1.0, bytes([0xF8])))
    assert tuple(arr_ia8[0, 0]) == (255, 255, 255, 8 * 17)
    arr_ia16 = decode_otex_rgba8(OtexHeader("ia16", TextureType.IA16, 1, 1, 0, 1.0, 1.0, bytes([42, 199])))
    assert tuple(arr_ia16[0, 0]) == (42, 42, 42, 199)


def test_o2r_repo_tldo_tlut_moro_obgi_and_mod_override(tmp_path: pathlib.Path) -> None:
    base_o2r = tmp_path / "oot.o2r"
    mods_dir = tmp_path / "mods"
    mods_dir.mkdir()
    mod_o2r = mods_dir / "custom.o2r"

    tlut_p = "scenes/nonmq/HIDAN_scene/HIDAN_sceneTLUT_0001"
    ci_p = "scenes/nonmq/HIDAN_scene/HIDAN_room_0Tex_0002"
    sub_dl_p = "scenes/nonmq/HIDAN_scene/subDL"
    root_dl_p = "scenes/nonmq/HIDAN_scene/rootDL"
    room_p = "scenes/nonmq/HIDAN_scene/HIDAN_room_0"
    scene_p = "scenes/nonmq/HIDAN_scene/HIDAN_scene"
    bg_p = "scenes/shared/market_alley_scene/market_alley_room_0Background_0001"

    # Create synthetic JFIF JPEG for OBGI
    bg_buf = io.BytesIO()
    Image.new("RGB", (320, 240), (32, 64, 96)).save(bg_buf, format="JPEG")
    obgi_blob = _otr_blob(MAGIC_OBGI, 0, struct.pack("<I", len(bg_buf.getvalue())) + bg_buf.getvalue() + b"\x00" * 16)

    # Create nested TLDO: rootDL sets TLUT, loads TLUT, calls subDL which loads CI8 tex!
    sub_body = bytearray(b"\x04" + b"\xff" * 7)
    sub_body += _make_g_set_timg_hash(ci_p)
    sub_body += struct.pack("<II", 0xF3000000, 0)  # G_LOADBLOCK
    sub_body += struct.pack("<II", 0xDF000000, 0)  # G_ENDDL

    root_body = bytearray(b"\x04" + b"\xff" * 7)
    root_body += _make_g_set_timg_hash(tlut_p)
    root_body += struct.pack("<II", 0xF0000000, 0)  # G_LOADTLUT
    root_body += _make_g_dl_hash(sub_dl_p, branch=0)
    root_body += struct.pack("<II", 0xDF000000, 0)

    # Create MORO scene (SetRoomList -> room_p) and room (SetObjectList -> object_torch2 0x0020)
    room_encoded = room_p.encode("utf-8")
    scene_body = (
        struct.pack("<IiI", 2, CMD_SET_ROOM_LIST, 1)
        + struct.pack("<i", len(room_encoded))
        + room_encoded
        + struct.pack("<ii", 0, 100)
        + struct.pack("<i", CMD_END_MARKER)
    )
    room_body = struct.pack("<IiIHHi", 2, CMD_SET_OBJECT_LIST, 2, 0x002C, 0x0020, CMD_END_MARKER)

    with zipfile.ZipFile(base_o2r, "w") as zf:
        zf.writestr(tlut_p, _otex_v0(TextureType.RGBA16, 16, 16, struct.pack(">H", 0xF801) * 256))
        zf.writestr(ci_p, _otex_v0(TextureType.CI8, 4, 4, b"\x00" * 16))
        zf.writestr(sub_dl_p, _otr_blob(MAGIC_TLDO, 0, bytes(sub_body)))
        zf.writestr(root_dl_p, _otr_blob(MAGIC_TLDO, 0, bytes(root_body)))
        zf.writestr(scene_p, _otr_blob(MAGIC_MORO, 0, scene_body))
        zf.writestr(room_p, _otr_blob(MAGIC_MORO, 0, room_body))
        zf.writestr(bg_p, obgi_blob)
        zf.writestr("objects/object_torch2/gTorchTex", _otex_v0(TextureType.RGBA16, 4, 4, b"\xff\xff" * 16))
        zf.writestr("objects/object_unused/gIgnoredTex", _otex_v0(TextureType.RGBA16, 4, 4, b"\xff\xff" * 16))

    # Add an alt/ TEX_FLAG_LOAD_AS_IMG override in mods_dir
    png_buf = io.BytesIO()
    Image.new("RGBA", (8, 8), (12, 34, 56, 255)).save(png_buf, format="PNG")
    with zipfile.ZipFile(mod_o2r, "w") as mzf:
        mzf.writestr(
            "alt/objects/object_torch2/gTorchTex",
            _otex_v1(TextureType.RGBA32, 8, 8, TEX_FLAG_LOAD_AS_IMG, png_buf.getvalue()),
        )

    repo = O2rRepository.open_archives(base_o2r, mods_dir)
    assert repo.ci_to_tluts[ci_p] == [tlut_p]

    decoded_bg = decode_obgi_jpeg(repo.backgrounds[bg_p], bg_p)
    assert decoded_bg.shape == (240, 320, 4)

    torch_rgba = decode_otex_rgba8(repo.textures["objects/object_torch2/gTorchTex"])
    assert torch_rgba.shape == (8, 8, 4)
    assert tuple(torch_rgba[0, 0]) == (12, 34, 56, 255)

    s6 = repo.collect_scenes6_resources()
    assert ci_p in s6
    assert bg_p in s6
    assert "objects/object_torch2/gTorchTex" in s6
    assert "objects/object_unused/gIgnoredTex" not in s6
