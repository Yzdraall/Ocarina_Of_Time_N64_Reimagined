"""Coherent PBR texture synthesis (DirectX Y-down normals, ORM maps, emissive masks) & mipchains."""

from __future__ import annotations

import dataclasses
from typing import List, Optional

import cv2
import numpy as np

from .classifier import MaterialProfile
from .upscaler import bleed_alpha_rgb


@dataclasses.dataclass
class PbrTextureSet:
    albedo_mips: List[np.ndarray]    # RGBA8 uint8 mipchain (sRGB data)
    normal_mips: List[np.ndarray]    # RGBA8 uint8 mipchain (DirectX Y-down tangent-space, UNORM)
    roughness_mips: List[np.ndarray] # RGBA8 uint8 mipchain (R=Roughness, G=Metallic, B=Cavity/AO, UNORM)
    emissive_mips: Optional[List[np.ndarray]] = None  # RGBA8 uint8 mipchain (sRGB) or None


def srgb_to_linear(c: np.ndarray) -> np.ndarray:
    """Convert normalized sRGB [0,1] float32 array to linear light."""
    return np.where(c <= 0.04045, c / 12.92, np.power((c + 0.055) / 1.055, 2.4)).astype(np.float32)


def linear_to_srgb(c: np.ndarray) -> np.ndarray:
    """Convert normalized linear light [0,1] float32 array back to sRGB [0,1]."""
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1.0 / 2.4) - 0.055).astype(np.float32)


def _compute_linear_height(rgba: np.ndarray) -> np.ndarray:
    rgb = rgba[:, :, :3].astype(np.float32) / 255.0
    lin = srgb_to_linear(rgb)
    h = 0.2126 * lin[:, :, 0] + 0.7152 * lin[:, :, 1] + 0.0722 * lin[:, :, 2]
    # Reduce sharp aliasing noise gently before spatial gradient extraction
    if min(h.shape) >= 8:
        h = cv2.GaussianBlur(h, (3, 3), 0.65)
    return h


def _wrap_blur(arr: np.ndarray, ksize: int, sigma: float) -> np.ndarray:
    pad = max(1, ksize // 2)
    padded = np.pad(arr, pad, mode="wrap")
    blurred = cv2.GaussianBlur(padded, (ksize, ksize), sigma, borderType=cv2.BORDER_CONSTANT)
    return blurred[pad:-pad, pad:-pad]


def generate_normal_map_dx(rgba: np.ndarray, strength: float) -> np.ndarray:
    """Compute multi-scale tangent-space normal map in DirectX Y-down convention (RGBA8 uint8).

    DirectX Y-down convention:
      - +X (R > 128): slope faces right (-dH/dx)
      - +Y (G > 128): slope faces downward along +V (-dH/dy, inverted vs OpenGL Y-up)
      - +Z (B > 128): pointing out of surface
    """
    height = _compute_linear_height(rgba)

    # Wrap-pad manually because OpenCV separable derivative filters reject BORDER_WRAP
    pad = 4
    h_pad = np.pad(height, pad, mode="wrap")
    fine_dx = cv2.Scharr(h_pad, cv2.CV_32F, 1, 0, borderType=cv2.BORDER_REPLICATE)[pad:-pad, pad:-pad] * (1.0 / 16.0)
    fine_dy = cv2.Scharr(h_pad, cv2.CV_32F, 0, 1, borderType=cv2.BORDER_REPLICATE)[pad:-pad, pad:-pad] * (1.0 / 16.0)

    coarse_h_pad = cv2.GaussianBlur(h_pad, (5, 5), 1.4, borderType=cv2.BORDER_REPLICATE)
    coarse_dx = cv2.Sobel(coarse_h_pad, cv2.CV_32F, 1, 0, ksize=3, borderType=cv2.BORDER_REPLICATE)[pad:-pad, pad:-pad] * (1.0 / 4.0)
    coarse_dy = cv2.Sobel(coarse_h_pad, cv2.CV_32F, 0, 1, ksize=3, borderType=cv2.BORDER_REPLICATE)[pad:-pad, pad:-pad] * (1.0 / 4.0)

    gx = 0.65 * fine_dx + 0.35 * coarse_dx
    gy = 0.65 * fine_dy + 0.35 * coarse_dy

    nx = -gx * strength
    ny = -gy * strength  # Inverted Y relative to OpenGL (+V down in image space == +Y DX)
    nz = np.ones_like(nx, dtype=np.float32)

    inv_len = 1.0 / np.sqrt(nx * nx + ny * ny + nz * nz + 1e-12)
    nx *= inv_len
    ny *= inv_len
    nz *= inv_len

    out = np.empty(rgba.shape, dtype=np.uint8)
    out[:, :, 0] = np.clip(np.round((nx * 0.5 + 0.5) * 255.0), 0.0, 255.0).astype(np.uint8)
    out[:, :, 1] = np.clip(np.round((ny * 0.5 + 0.5) * 255.0), 0.0, 255.0).astype(np.uint8)
    out[:, :, 2] = np.clip(np.round((nz * 0.5 + 0.5) * 255.0), 128.0, 255.0).astype(np.uint8)
    out[:, :, 3] = 255
    return out


def generate_orm_map(rgba: np.ndarray, profile: MaterialProfile) -> np.ndarray:
    """Synthesize coherent ORM map: R=Roughness, G=Metallic, B=Cavity/AO, A=255."""
    h, w, _ = rgba.shape
    luma = _compute_linear_height(rgba)
    rgb = rgba[:, :, :3].astype(np.float32) / 255.0
    max_c = rgb.max(axis=2)
    min_c = rgb.min(axis=2)
    sat = np.where(max_c > 1e-4, (max_c - min_c) / np.maximum(max_c, 1e-4), 0.0)

    # Local high-frequency contrast drives micro-roughness & cavity estimation
    local_mean = _wrap_blur(luma, 7, 1.8) if min(h, w) >= 4 else luma
    cavity_delta = np.clip(local_mean - luma, 0.0, 0.5) * 2.0  # dark crevices = higher cavity
    ao = np.clip(1.0 - cavity_delta * profile.ao_strength, 0.25, 1.0)

    # Crevices are rougher than worn high spots
    rough_t = np.clip((1.0 - luma) * 0.55 + cavity_delta * 0.45, 0.0, 1.0)
    roughness = profile.roughness_min + rough_t * (profile.roughness_max - profile.roughness_min)

    if profile.metallic > 0.05:
        # Bright low-saturation or gold/brass areas keep strong metallic; dark grime/rust drops metallic
        rust_or_dirt = np.clip(cavity_delta * 0.8, 0.0, 0.5)
        metallic = np.clip(profile.metallic * (0.75 + 0.25 * luma - rust_or_dirt), 0.0, 1.0)
        # Allow saturated colored paints on shields/tunics inside metal textures to soften slightly
        paint_damp = np.clip(sat * 0.35, 0.0, 0.3)
        metallic = np.clip(metallic - paint_damp * 0.4, 0.0, 1.0)
    else:
        metallic = np.zeros_like(luma, dtype=np.float32)

    out = np.empty((h, w, 4), dtype=np.uint8)
    out[:, :, 0] = np.clip(np.round(roughness * 255.0), 0.0, 255.0).astype(np.uint8)
    out[:, :, 1] = np.clip(np.round(metallic * 255.0), 0.0, 255.0).astype(np.uint8)
    out[:, :, 2] = np.clip(np.round(ao * 255.0), 0.0, 255.0).astype(np.uint8)
    out[:, :, 3] = 255
    return out


def generate_emissive_mask(rgba: np.ndarray, profile: MaterialProfile) -> Optional[np.ndarray]:
    """Generate an emissive RGBA8 mask ONLY for genuinely glowing emissive materials."""
    if not profile.allow_emissive:
        return None

    alpha = rgba[:, :, 3].astype(np.float32) / 255.0
    rgb = rgba[:, :, :3].astype(np.float32) / 255.0
    max_c = rgb.max(axis=2)
    min_c = rgb.min(axis=2)
    sat = np.where(max_c > 1e-4, (max_c - min_c) / np.maximum(max_c, 1e-4), 0.0)
    luma = 0.2126 * rgb[:, :, 0] + 0.7152 * rgb[:, :, 1] + 0.0722 * rgb[:, :, 2]

    # Glow score prioritizes bright pixels with rich color OR pure glowing cores
    glow_score = np.maximum(luma, max_c * (0.65 + 0.35 * sat)) * alpha
    mask = np.clip((glow_score - profile.emissive_threshold) / max(1e-4, 1.0 - profile.emissive_threshold), 0.0, 1.0)

    if float(mask.max()) < 0.12 or float((mask > 0.1).mean()) < 0.005:
        return None

    # Smooth softly so emissive edges don't flicker
    if min(rgba.shape[0], rgba.shape[1]) >= 4:
        mask = cv2.GaussianBlur(mask, (3, 3), 0.7)

    emi_rgb = np.clip(rgb * mask[:, :, None] * profile.emissive_boost * 255.0, 0.0, 255.0).astype(np.uint8)
    out = np.empty_like(rgba)
    out[:, :, :3] = emi_rgb
    out[:, :, 3] = 255
    return out


def generate_rgba_mipchain(base_rgba: np.ndarray, srgb: bool = True) -> List[np.ndarray]:
    """Generate full mipmap pyramid down to 1x1 in linear light (preserving alpha color-bleed)."""
    mips: List[np.ndarray] = [base_rgba]
    cur = base_rgba
    h, w, _ = cur.shape
    while w > 1 or h > 1:
        nw = max(1, w // 2)
        nh = max(1, h // 2)
        if srgb:
            lin = srgb_to_linear(cur[:, :, :3].astype(np.float32) / 255.0)
            a = cur[:, :, 3:4].astype(np.float32) / 255.0
            # Box downsample 2x2 cleanly
            ds_lin = cv2.resize(lin, (nw, nh), interpolation=cv2.INTER_AREA)
            ds_a = cv2.resize(a[:, :, 0], (nw, nh), interpolation=cv2.INTER_AREA)
            nxt = np.empty((nh, nw, 4), dtype=np.uint8)
            nxt[:, :, :3] = np.clip(np.round(linear_to_srgb(ds_lin) * 255.0), 0.0, 255.0).astype(np.uint8)
            nxt[:, :, 3] = np.clip(np.round(ds_a * 255.0), 0.0, 255.0).astype(np.uint8)
            nxt = bleed_alpha_rgb(nxt)
        else:
            nxt = cv2.resize(cur, (nw, nh), interpolation=cv2.INTER_AREA)
        mips.append(nxt)
        cur = nxt
        w, h = nw, nh
    return mips


def generate_normal_mipchain_dx(base_normal_rgba: np.ndarray) -> List[np.ndarray]:
    """Generate mipmap pyramid for DirectX normal maps, renormalizing tangent vectors per mip."""
    mips: List[np.ndarray] = [base_normal_rgba]
    cur = base_normal_rgba
    h, w, _ = cur.shape
    while w > 1 or h > 1:
        nw = max(1, w // 2)
        nh = max(1, h // 2)
        vec = (cur[:, :, :3].astype(np.float32) / 255.0) * 2.0 - 1.0
        ds = cv2.resize(vec, (nw, nh), interpolation=cv2.INTER_AREA)
        norms = np.sqrt(np.sum(ds * ds, axis=2, keepdims=True))
        flat = norms[:, :, 0] < 1e-4
        ds[flat] = np.array([0.0, 0.0, 1.0], dtype=np.float32)
        norms[flat] = 1.0
        ds = ds / norms
        nxt = np.empty((nh, nw, 4), dtype=np.uint8)
        nxt[:, :, :3] = np.clip(np.round((ds * 0.5 + 0.5) * 255.0), 0.0, 255.0).astype(np.uint8)
        nxt[:, :, 3] = 255
        mips.append(nxt)
        cur = nxt
        w, h = nw, nh
    return mips


def synthesize_pbr_set(albedo_rgba: np.ndarray, profile: MaterialProfile) -> PbrTextureSet:
    """Build complete albedo, DirectX Y-down normal, ORM, and optional emissive mipchains."""
    albedo_mips = generate_rgba_mipchain(albedo_rgba, srgb=True)
    nrm_base = generate_normal_map_dx(albedo_rgba, strength=profile.normal_strength)
    normal_mips = generate_normal_mipchain_dx(nrm_base)
    orm_base = generate_orm_map(albedo_rgba, profile)
    roughness_mips = generate_rgba_mipchain(orm_base, srgb=False)
    emi_base = generate_emissive_mask(albedo_rgba, profile)
    emissive_mips = generate_rgba_mipchain(emi_base, srgb=True) if emi_base is not None else None
    return PbrTextureSet(
        albedo_mips=albedo_mips,
        normal_mips=normal_mips,
        roughness_mips=roughness_mips,
        emissive_mips=emissive_mips,
    )
