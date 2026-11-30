"""Microsoft DDS (DX10) writer & reader with optional texconv.exe BC7 compression and RGBA8 fallback."""

from __future__ import annotations

import dataclasses
import math
import os
import pathlib
import shutil
import subprocess
import tempfile
from typing import List, Optional, Tuple

import numpy as np
from PIL import Image

DDS_MAGIC = b"DDS "
DDSD_CAPS = 0x1
DDSD_HEIGHT = 0x2
DDSD_WIDTH = 0x4
DDSD_PITCH = 0x8
DDSD_PIXELFORMAT = 0x1000
DDSD_MIPMAPCOUNT = 0x20000
DDSD_LINEARSIZE = 0x80000

DDPF_FOURCC = 0x4
DDSCAPS_COMPLEX = 0x8
DDSCAPS_TEXTURE = 0x1000
DDSCAPS_MIPMAP = 0x400000

D3D11_RESOURCE_DIMENSION_TEXTURE2D = 3

DXGI_FORMAT_R8G8B8A8_UNORM = 28
DXGI_FORMAT_R8G8B8A8_UNORM_SRGB = 29
DXGI_FORMAT_BC7_UNORM = 98
DXGI_FORMAT_BC7_UNORM_SRGB = 99

DDS_DX10_HEADER_SIZE = 4 + 124 + 20  # 148 bytes


@dataclasses.dataclass(frozen=True)
class DdsInfo:
    path: pathlib.Path
    width: int
    height: int
    mip_count: int
    dxgi_format: int
    resource_dimension: int
    array_size: int
    data_bytes: int
    expected_data_bytes: int
    payload: bytes


def expected_mip_count(width: int, height: int) -> int:
    return int(math.floor(math.log2(max(width, height)))) + 1


def expected_dxgi_payload_bytes(width: int, height: int, mip_count: int, dxgi_format: int) -> int:
    total = 0
    w, h = width, height
    is_bc7 = dxgi_format in (DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB)
    for _ in range(mip_count):
        if is_bc7:
            bw = max(1, (w + 3) // 4)
            bh = max(1, (h + 3) // 4)
            total += bw * bh * 16
        else:
            total += w * h * 4
        w = max(1, w // 2)
        h = max(1, h // 2)
    return total


def build_dx10_dds_bytes(mips: List[np.ndarray], srgb: bool) -> bytes:
    """Serialize a complete RGBA8 mipmap chain into a DX10 DDS byte buffer."""
    if not mips:
        raise ValueError("Mipchain cannot be empty")
    h0, w0, c0 = mips[0].shape
    if c0 != 4:
        raise ValueError(f"Expected 4 RGBA channels, got {c0}")

    dxgi_fmt = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB if srgb else DXGI_FORMAT_R8G8B8A8_UNORM
    flags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_MIPMAPCOUNT
    pitch = w0 * 4
    caps = DDSCAPS_TEXTURE | DDSCAPS_MIPMAP | DDSCAPS_COMPLEX

    import struct

    header = bytearray(DDS_DX10_HEADER_SIZE)
    header[0:4] = DDS_MAGIC
    # DDS_HEADER (124 bytes starting at offset 4)
    struct.pack_into(
        "<7I",
        header,
        4,
        124,          # dwSize
        flags,        # dwFlags
        h0,           # dwHeight
        w0,           # dwWidth
        pitch,        # dwPitchOrLinearSize
        1,            # dwDepth
        len(mips),    # dwMipMapCount
    )
    # DDS_PIXELFORMAT at offset 4 + 72 = 76
    struct.pack_into("<2I4s5I", header, 76, 32, DDPF_FOURCC, b"DX10", 0, 0, 0, 0, 0)
    # dwCaps at offset 4 + 104 = 108
    struct.pack_into("<5I", header, 108, caps, 0, 0, 0, 0)
    # DDS_HEADER_DXT10 at offset 128
    struct.pack_into(
        "<5I",
        header,
        128,
        dxgi_fmt,
        D3D11_RESOURCE_DIMENSION_TEXTURE2D,
        0,
        1,
        0,
    )

    chunks = [bytes(header)]
    ew, eh = w0, h0
    for mip in mips:
        mh, mw, mc = mip.shape
        if (mw, mh, mc) != (ew, eh, 4):
            raise ValueError(f"Unexpected mip shape {(mw, mh, mc)}, expected {(ew, eh, 4)}")
        chunks.append(np.ascontiguousarray(mip, dtype=np.uint8).tobytes())
        ew = max(1, ew // 2)
        eh = max(1, eh // 2)
    return b"".join(chunks)


def find_texconv(explicit_path: Optional[pathlib.Path] = None) -> Optional[pathlib.Path]:
    """Locate texconv.exe if present without expensive filesystem scans."""
    if explicit_path is not None:
        return explicit_path if explicit_path.is_file() else None
    env_p = os.environ.get("TEXCONV_PATH")
    if env_p:
        p = pathlib.Path(env_p)
        if p.is_file():
            return p
    local_bin = pathlib.Path(__file__).resolve().parent / "bin" / "texconv.exe"
    if local_bin.is_file():
        return local_bin
    which = shutil.which("texconv.exe") or shutil.which("texconv")
    if which:
        return pathlib.Path(which)
    return None


def write_dds(
    out_path: pathlib.Path,
    mips: List[np.ndarray],
    srgb: bool,
    encoder: str = "auto",
    texconv_path: Optional[pathlib.Path] = None,
) -> int:
    """Write mipchain to DX10 DDS using BC7 (if texconv available) or RGBA8 fallback.

    Returns the written DXGI_FORMAT integer code.
    """
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tc = find_texconv(texconv_path) if encoder in ("auto", "bc7") else None
    if encoder == "bc7" and tc is None:
        raise FileNotFoundError("BC7 encoder requested (--encoder bc7), but texconv.exe was not found")

    if tc is not None:
        dxgi_fmt = DXGI_FORMAT_BC7_UNORM_SRGB if srgb else DXGI_FORMAT_BC7_UNORM
        fmt_str = "BC7_UNORM_SRGB" if srgb else "BC7_UNORM"
        _encode_via_texconv(tc, mips[0], out_path, fmt_str, srgb=srgb)
        return dxgi_fmt

    raw_bytes = build_dx10_dds_bytes(mips, srgb=srgb)
    out_path.write_bytes(raw_bytes)
    return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB if srgb else DXGI_FORMAT_R8G8B8A8_UNORM


def _encode_via_texconv(
    texconv_exe: pathlib.Path,
    base_rgba: np.ndarray,
    out_path: pathlib.Path,
    bc7_format: str,
    srgb: bool,
) -> None:
    with tempfile.TemporaryDirectory(prefix="oot_dds_") as tmp_dir:
        tmp = pathlib.Path(tmp_dir)
        src_png = tmp / (out_path.stem + ".png")
        Image.fromarray(base_rgba, mode="RGBA").save(src_png)
        cmd = [
            str(texconv_exe),
            "-nologo",
            "-y",
            "-ft",
            "dds",
            "-dx10",
            "-f",
            bc7_format,
            "-m",
            "0",
        ]
        if srgb:
            cmd.extend(["-srgbi", "-srgbo"])
        cmd.extend(["-o", str(tmp), str(src_png)])
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if proc.returncode != 0:
            raise RuntimeError(f"texconv failed ({proc.returncode}): {proc.stderr or proc.stdout}")
        produced = tmp / (out_path.stem + ".dds")
        if not produced.is_file():
            raise FileNotFoundError(f"texconv did not produce expected file {produced}")
        shutil.move(str(produced), str(out_path))


def read_dds_info(path: pathlib.Path, read_payload: bool = False) -> DdsInfo:
    """Parse Microsoft DDS + DX10 header for verification & unit testing."""
    import struct

    raw = path.read_bytes()
    if len(raw) < DDS_DX10_HEADER_SIZE:
        raise ValueError(f"DDS file too small ({len(raw)} bytes): {path}")
    if raw[0:4] != DDS_MAGIC:
        raise ValueError(f"Invalid DDS magic in {path}: {raw[0:4]!r}")

    dw_size, _flags, height, width, _pitch, _depth, mip_count = struct.unpack_from("<7I", raw, 4)
    if dw_size != 124:
        raise ValueError(f"Invalid DDS_HEADER size {dw_size} in {path}")

    pf_size, pf_flags, fourcc = struct.unpack_from("<2I4s", raw, 76)
    if pf_size != 32 or not (pf_flags & DDPF_FOURCC) or fourcc != b"DX10":
        raise ValueError(f"DDS file missing DX10 FourCC extension header: {path}")

    dxgi_format, res_dim, _misc, array_size, _misc2 = struct.unpack_from("<5I", raw, 128)
    payload = raw[DDS_DX10_HEADER_SIZE:]
    expected_bytes = expected_dxgi_payload_bytes(width, height, mip_count, dxgi_format)

    return DdsInfo(
        path=path,
        width=width,
        height=height,
        mip_count=mip_count,
        dxgi_format=dxgi_format,
        resource_dimension=res_dim,
        array_size=array_size,
        data_bytes=len(payload),
        expected_data_bytes=expected_bytes,
        payload=payload if read_payload else b"",
    )


def extract_rgba8_mips(info: DdsInfo) -> List[np.ndarray]:
    """Slice RGBA8 DX10 DDS payload into list of (H, W, 4) uint8 numpy arrays per mip."""
    if info.dxgi_format not in (DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB):
        raise ValueError(f"extract_rgba8_mips requires RGBA8 DXGI format, got {info.dxgi_format}")
    mips: List[np.ndarray] = []
    pos = 0
    w, h = info.width, info.height
    for _ in range(info.mip_count):
        sz = w * h * 4
        arr = np.frombuffer(info.payload, dtype=np.uint8, count=sz, offset=pos).reshape(h, w, 4).copy()
        mips.append(arr)
        pos += sz
        w = max(1, w // 2)
        h = max(1, h // 2)
    return mips
