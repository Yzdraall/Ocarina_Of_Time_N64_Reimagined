"""Decoders for Shipwright/Torch O2R binary textures (OTEX) and backgrounds (OBGI)."""

from __future__ import annotations

import io
from dataclasses import dataclass
from enum import IntEnum
from typing import Optional

import numpy as np
from PIL import Image

TEX_FLAG_LOAD_AS_RAW = 1 << 0
TEX_FLAG_LOAD_AS_IMG = 1 << 1


class TextureType(IntEnum):
    ERROR = 0
    RGBA32 = 1
    RGBA16 = 2
    CI4 = 3
    CI8 = 4
    I4 = 5
    I8 = 6
    IA4 = 7
    IA8 = 8
    IA16 = 9


@dataclass(frozen=True)
class OtexHeader:
    """Parsed OTEX payload metadata from an O2R archive entry."""

    path: str
    tex_type: TextureType
    width: int
    height: int
    flags: int
    h_byte_scale: float
    v_pixel_scale: float
    image_data: bytes
    version: int = 0


def decode_tlut_rgba8(tlut: OtexHeader) -> np.ndarray:
    """Decode a Shipwright TLUT (RGBA16/IA16/RGBA32) into a 256x4 uint8 lookup table."""
    lut = np.zeros((256, 4), dtype=np.uint8)
    raw = np.frombuffer(tlut.image_data, dtype=np.uint8)

    if tlut.tex_type == TextureType.RGBA16:
        count = min(256, len(raw) // 2)
        if count == 0:
            return lut
        pairs = raw[: count * 2].reshape(count, 2)
        b0 = pairs[:, 0].astype(np.uint16)
        b1 = pairs[:, 1].astype(np.uint16)
        r = ((b0 >> 3) * 0xFF) // 0x1F
        g = ((((b0 & 7) << 2) | (b1 >> 6)) * 0xFF) // 0x1F
        b = (((b1 >> 1) & 0x1F) * 0xFF) // 0x1F
        a = (b1 & 1) * 255
        lut[:count, 0] = r.astype(np.uint8)
        lut[:count, 1] = g.astype(np.uint8)
        lut[:count, 2] = b.astype(np.uint8)
        lut[:count, 3] = a.astype(np.uint8)
        return lut

    if tlut.tex_type == TextureType.IA16:
        count = min(256, len(raw) // 2)
        if count == 0:
            return lut
        pairs = raw[: count * 2].reshape(count, 2)
        intensity = pairs[:, 0]
        alpha = pairs[:, 1]
        lut[:count, 0] = intensity
        lut[:count, 1] = intensity
        lut[:count, 2] = intensity
        lut[:count, 3] = alpha
        return lut

    if tlut.tex_type == TextureType.RGBA32:
        count = min(256, len(raw) // 4)
        if count > 0:
            lut[:count] = raw[: count * 4].reshape(count, 4)
        return lut

    raise ValueError(f"Unsupported TLUT texture type {tlut.tex_type!r} in {tlut.path}")


def decode_otex_rgba8(tex: OtexHeader, tlut: Optional[OtexHeader] = None) -> np.ndarray:
    """Decode an OTEX binary texture resource to an (H, W, 4) uint8 RGBA array."""
    if tex.width <= 0 or tex.height <= 0:
        raise ValueError(f"Invalid dimensions {tex.width}x{tex.height} for {tex.path}")

    if tex.flags & TEX_FLAG_LOAD_AS_IMG:
        with Image.open(io.BytesIO(tex.image_data)) as img:
            rgba = img.convert("RGBA")
            return np.array(rgba, dtype=np.uint8)

    if (tex.flags & TEX_FLAG_LOAD_AS_RAW) and tex.tex_type not in (TextureType.CI4, TextureType.CI8):
        expected = tex.width * tex.height * 4
        if len(tex.image_data) >= expected:
            return np.frombuffer(tex.image_data[:expected], dtype=np.uint8).reshape(tex.height, tex.width, 4).copy()

    w, h = tex.width, tex.height
    n_pixels = w * h
    raw = np.frombuffer(tex.image_data, dtype=np.uint8)

    if tex.tex_type == TextureType.RGBA32:
        need = n_pixels * 4
        buf = _pad_or_slice(raw, need)
        return buf.reshape(h, w, 4).copy()

    if tex.tex_type == TextureType.RGBA16:
        need = n_pixels * 2
        buf = _pad_or_slice(raw, need).reshape(n_pixels, 2)
        b0 = buf[:, 0].astype(np.uint16)
        b1 = buf[:, 1].astype(np.uint16)
        out = np.empty((n_pixels, 4), dtype=np.uint8)
        out[:, 0] = (((b0 >> 3) * 0xFF) // 0x1F).astype(np.uint8)
        out[:, 1] = (((((b0 & 7) << 2) | (b1 >> 6)) * 0xFF) // 0x1F).astype(np.uint8)
        out[:, 2] = ((((b1 >> 1) & 0x1F) * 0xFF) // 0x1F).astype(np.uint8)
        out[:, 3] = ((b1 & 1) * 255).astype(np.uint8)
        return out.reshape(h, w, 4)

    if tex.tex_type == TextureType.CI8:
        if tlut is None:
            raise ValueError(f"CI8 texture '{tex.path}' requires a TLUT palette")
        lut = decode_tlut_rgba8(tlut)
        idx = _pad_or_slice(raw, n_pixels)
        return lut[idx].reshape(h, w, 4).copy()

    if tex.tex_type == TextureType.CI4:
        if tlut is None:
            raise ValueError(f"CI4 texture '{tex.path}' requires a TLUT palette")
        lut = decode_tlut_rgba8(tlut)
        byte_count = (n_pixels + 1) // 2
        packed = _pad_or_slice(raw, byte_count)
        indices = np.empty(byte_count * 2, dtype=np.uint8)
        indices[0::2] = (packed >> 4) & 0x0F
        indices[1::2] = packed & 0x0F
        return lut[indices[:n_pixels]].reshape(h, w, 4).copy()

    if tex.tex_type == TextureType.I8:
        buf = _pad_or_slice(raw, n_pixels)
        out = np.repeat(buf[:, None], 4, axis=1)
        return out.reshape(h, w, 4)

    if tex.tex_type == TextureType.I4:
        byte_count = (n_pixels + 1) // 2
        packed = _pad_or_slice(raw, byte_count)
        nibbles = np.empty(byte_count * 2, dtype=np.uint8)
        nibbles[0::2] = ((packed >> 4) & 0x0F) * 0x11
        nibbles[1::2] = (packed & 0x0F) * 0x11
        vals = nibbles[:n_pixels]
        out = np.repeat(vals[:, None], 4, axis=1)
        return out.reshape(h, w, 4)

    if tex.tex_type == TextureType.IA16:
        need = n_pixels * 2
        buf = _pad_or_slice(raw, need).reshape(n_pixels, 2)
        out = np.empty((n_pixels, 4), dtype=np.uint8)
        out[:, 0] = buf[:, 0]
        out[:, 1] = buf[:, 0]
        out[:, 2] = buf[:, 0]
        out[:, 3] = buf[:, 1]
        return out.reshape(h, w, 4)

    if tex.tex_type == TextureType.IA8:
        buf = _pad_or_slice(raw, n_pixels)
        color = ((buf >> 4) & 0x0F).astype(np.uint16) * 0x11
        alpha = (buf & 0x0F).astype(np.uint16) * 0x11
        out = np.empty((n_pixels, 4), dtype=np.uint8)
        out[:, 0] = color.astype(np.uint8)
        out[:, 1] = color.astype(np.uint8)
        out[:, 2] = color.astype(np.uint8)
        out[:, 3] = alpha.astype(np.uint8)
        return out.reshape(h, w, 4)

    if tex.tex_type == TextureType.IA4:
        byte_count = (n_pixels + 1) // 2
        packed = _pad_or_slice(raw, byte_count)
        nibbles = np.empty(byte_count * 2, dtype=np.uint8)
        nibbles[0::2] = (packed >> 4) & 0x0F
        nibbles[1::2] = packed & 0x0F
        nibbles = nibbles[:n_pixels]
        color = (((nibbles >> 1) & 0x07).astype(np.uint16) * 255) // 7
        alpha = (nibbles & 1).astype(np.uint8) * 255
        out = np.empty((n_pixels, 4), dtype=np.uint8)
        out[:, 0] = color.astype(np.uint8)
        out[:, 1] = color.astype(np.uint8)
        out[:, 2] = color.astype(np.uint8)
        out[:, 3] = alpha
        return out.reshape(h, w, 4)

    raise ValueError(f"Unsupported OTEX texture type {tex.tex_type!r} in {tex.path}")


def decode_obgi_jpeg(payload: bytes, resource_path: str = "<obgi>") -> np.ndarray:
    """Decode an OBGI pre-rendered JPEG background payload into an (H, W, 4) uint8 RGBA array."""
    soi = payload.find(b"\xff\xd8")
    if soi < 0:
        raise ValueError(f"Missing JPEG SOI marker in OBGI resource '{resource_path}'")
    eoi = payload.find(b"\xff\xd9", soi + 2)
    jpeg_bytes = payload[soi : eoi + 2] if eoi > soi else payload[soi:]
    with Image.open(io.BytesIO(jpeg_bytes)) as img:
        rgba = img.convert("RGBA")
        arr = np.array(rgba, dtype=np.uint8)
        arr[:, :, 3] = 255
        return arr


def _pad_or_slice(arr: np.ndarray, need: int) -> np.ndarray:
    if len(arr) >= need:
        return arr[:need]
    padded = np.zeros(need, dtype=np.uint8)
    padded[: len(arr)] = arr
    return padded
