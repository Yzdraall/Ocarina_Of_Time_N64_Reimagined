"""Edge-preserving HD upscaler, alpha-border color bleed, and 320x240 BgJpeg denoiser."""

from __future__ import annotations

import pathlib
from typing import Optional, Tuple

import cv2
import numpy as np


def nearest_pot_ge(value: int, min_val: int = 4, max_val: int = 2048) -> int:
    """Return power-of-two dimension bounded within [min_val, max_val]."""
    v = max(min_val, min(value, max_val))
    p = min_val
    while p < v and p < max_val:
        p <<= 1
    if p > max_val:
        p = max_val
    # Choose closer POT if rounding up jumps past 1.4x (except keep >= min_val)
    prev = p >> 1
    if prev >= min_val and (p - v) > (v - prev) * 1.35:
        return prev
    return p


def bleed_alpha_rgb(rgba: np.ndarray, alpha_threshold: int = 8, passes: int = 8) -> np.ndarray:
    """Propagate RGB colors from opaque pixels into transparent borders (alpha <= threshold).

    Prevents dark/magenta halo artifacts during bilinear/Lanczos resampling and mipmap filtering.
    """
    out = rgba.copy()
    alpha = out[:, :, 3]
    valid = alpha > alpha_threshold
    if np.all(valid) or not np.any(valid):
        return out

    # Use OpenCV Euclidean distance transform Voronoi nearest-opaque label fill in a single pass
    invalid_u8 = (~valid).astype(np.uint8)
    _dist, labels = cv2.distanceTransformWithLabels(
        invalid_u8, cv2.DIST_L2, cv2.DIST_MASK_PRECISE, labelType=cv2.DIST_LABEL_PIXEL
    )
    # OpenCV assigns positive labels 1..K to zero-pixels of invalid_u8 (i.e. valid opaque pixels)
    ys, xs = np.nonzero(valid)
    # Build lookup indexed by label (label index 0 reserved)
    h, w = alpha.shape
    label_to_rgb = np.zeros((h * w + 1, 3), dtype=np.uint8)
    valid_labels = labels[ys, xs]
    label_to_rgb[valid_labels] = out[ys, xs, :3]

    need_fill = ~valid
    filled_rgb = label_to_rgb[labels[need_fill]]
    out_rgb = out[:, :, :3]
    out_rgb[need_fill] = filled_rgb
    return out


def compute_target_size(
    src_w: int,
    src_h: int,
    scale: int,
    is_bgjpeg: bool,
    max_dim: int = 2048,
) -> Tuple[int, int]:
    """Determine D3D11-friendly output dimensions for 3D POT textures vs 4:3 BgJpeg."""
    if is_bgjpeg:
        # Preserve exact 4:3 BgJpeg scaling (320x240 -> 1280x960 at 4x or 640x480 at 2x)
        if (src_w, src_h) == (320, 240):
            s = 4 if scale >= 4 else 2
            return 320 * s, 240 * s
        tw = max(4, ((src_w * scale + 3) // 4) * 4)
        th = max(4, ((src_h * scale + 3) // 4) * 4)
        return min(tw, max_dim), min(th, max_dim)

    raw_w = min(src_w * scale, max_dim)
    raw_h = min(src_h * scale, max_dim)
    return nearest_pot_ge(raw_w, 4, max_dim), nearest_pot_ge(raw_h, 4, max_dim)


def upscale_rgba(
    rgba: np.ndarray,
    scale: int = 4,
    is_bgjpeg: bool = False,
    upscaler_mode: str = "auto",
    onnx_model_path: Optional[pathlib.Path] = None,
    max_dim: int = 2048,
) -> np.ndarray:
    """Upscale an RGBA8 texture cleanly without plastic halos while preserving cutout alpha."""
    if rgba.ndim != 3 or rgba.shape[2] != 4:
        raise ValueError(f"Expected (H, W, 4) RGBA array, got {rgba.shape}")

    src_h, src_w, _ = rgba.shape
    dst_w, dst_h = compute_target_size(src_w, src_h, scale=scale, is_bgjpeg=is_bgjpeg, max_dim=max_dim)

    # Color-bleed transparent pixels BEFORE spatial interpolation so cutout boundaries stay clean
    pre = bleed_alpha_rgb(rgba)
    src_alpha = pre[:, :, 3]
    is_binary_alpha = bool(np.all((src_alpha <= 8) | (src_alpha >= 247)))
    all_opaque = bool(np.all(src_alpha >= 250))

    if is_bgjpeg:
        rgb_up = _upscale_bgjpeg_rgb(pre[:, :, :3], dst_w, dst_h)
        alpha_up = np.full((dst_h, dst_w), 255, dtype=np.uint8)
        out = np.dstack([rgb_up, alpha_up])
        return bleed_alpha_rgb(out)

    # Optional ONNX super-resolution model path (when explicitly provided)
    if upscaler_mode in ("auto", "onnx") and onnx_model_path is not None and onnx_model_path.is_file():
        rgb_up = _try_onnx_upscale_rgb(pre[:, :, :3], dst_w, dst_h, onnx_model_path)
    else:
        if upscaler_mode == "onnx":
            raise FileNotFoundError("ONNX upscaler requested but no valid --onnx-model file was provided")
        rgb_up = _upscale_classical_rgb(pre[:, :, :3], dst_w, dst_h)

    if all_opaque:
        alpha_up = np.full((dst_h, dst_w), 255, dtype=np.uint8)
    else:
        alpha_up = cv2.resize(src_alpha, (dst_w, dst_h), interpolation=cv2.INTER_CUBIC)
        if is_binary_alpha:
            # Keep crisp vegetation/grate edges with gentle anti-aliased transition band
            alpha_up = np.clip((alpha_up.astype(np.float32) - 127.0) * 1.45 + 127.0, 0.0, 255.0).astype(np.uint8)

    out = np.dstack([rgb_up, alpha_up])
    return bleed_alpha_rgb(out)


def _upscale_classical_rgb(rgb: np.ndarray, dst_w: int, dst_h: int) -> np.ndarray:
    """Multi-step edge-preserving Lanczos upscale + restrained micro-contrast without halos."""
    h, w, _ = rgb.shape
    cur = rgb
    # Step in 2x stages when scaling 4x so edge contours sharpen naturally before final pass
    if dst_w >= w * 3 and dst_h >= h * 3:
        mid_w = max(w * 2, (w + dst_w) // 2)
        mid_h = max(h * 2, (h + dst_h) // 2)
        cur = cv2.resize(cur, (mid_w, mid_h), interpolation=cv2.INTER_LANCZOS4)
        cur = _edge_preserve_detail(cur, sigma_s=1.0, sigma_c=14.0, detail_gain=0.14)

    up = cv2.resize(cur, (dst_w, dst_h), interpolation=cv2.INTER_LANCZOS4)
    return _edge_preserve_detail(up, sigma_s=1.3, sigma_c=18.0, detail_gain=0.16)


def _upscale_bgjpeg_rgb(rgb: np.ndarray, dst_w: int, dst_h: int) -> np.ndarray:
    """Dedicated 320x240 -> 1280x960 BgJpeg deblocking + gentle detail enhancement."""
    # Suppress 8x8 JPEG mosquito noise gently on luma/chroma before 4x resize
    clean = cv2.bilateralFilter(rgb, d=5, sigmaColor=16.0, sigmaSpace=1.6)
    # Blend back 35% of original to keep hand-painted architectural lines sharp
    base = cv2.addWeighted(rgb, 0.35, clean, 0.65, 0.0)
    mid = cv2.resize(base, (max(dst_w // 2, rgb.shape[1]), max(dst_h // 2, rgb.shape[0])), interpolation=cv2.INTER_LANCZOS4)
    up = cv2.resize(mid, (dst_w, dst_h), interpolation=cv2.INTER_LANCZOS4)
    return _edge_preserve_detail(up, sigma_s=1.4, sigma_c=15.0, detail_gain=0.12)


def _edge_preserve_detail(rgb: np.ndarray, sigma_s: float, sigma_c: float, detail_gain: float) -> np.ndarray:
    """Enhance local edge micro-contrast while clamping halo overshoot strictly."""
    if rgb.shape[0] < 4 or rgb.shape[1] < 4:
        return rgb
    smooth = cv2.bilateralFilter(rgb, d=5, sigmaColor=sigma_c, sigmaSpace=sigma_s)
    f_orig = rgb.astype(np.float32)
    f_smooth = smooth.astype(np.float32)
    detail = np.clip(f_orig - f_smooth, -14.0, 14.0)
    out = np.clip(f_orig + detail * detail_gain, 0.0, 255.0)
    return out.astype(np.uint8)


def _try_onnx_upscale_rgb(
    rgb: np.ndarray,
    dst_w: int,
    dst_h: int,
    model_path: pathlib.Path,
) -> np.ndarray:
    """Run optional ONNX super-resolution model on RGB float32 NCHW, then resize cleanly to (dst_w, dst_h)."""
    import onnxruntime as ort  # type: ignore

    sess = ort.InferenceSession(str(model_path), providers=["CPUExecutionProvider"])
    inp = sess.get_inputs()[0]
    arr = (rgb.astype(np.float32) / 255.0).transpose(2, 0, 1)[None, ...]
    pred = sess.run(None, {inp.name: arr})[0]
    out_rgb = np.clip(pred[0].transpose(1, 2, 0) * 255.0, 0.0, 255.0).astype(np.uint8)
    if (out_rgb.shape[1], out_rgb.shape[0]) != (dst_w, dst_h):
        out_rgb = cv2.resize(out_rgb, (dst_w, dst_h), interpolation=cv2.INTER_LANCZOS4)
    return out_rgb
