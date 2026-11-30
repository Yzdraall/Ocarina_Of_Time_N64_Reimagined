"""Unit tests for HUD filtering, classification, alpha bleed, BgJpeg, DirectX Y-down normals, and PBR maps."""

from __future__ import annotations

import numpy as np

from hd_asset_pipeline.classifier import classify_resource, should_exclude_hud_or_non_texture
from hd_asset_pipeline.pbr import (
    generate_normal_map_dx,
    generate_normal_mipchain_dx,
    synthesize_pbr_set,
)
from hd_asset_pipeline.upscaler import bleed_alpha_rgb, upscale_rgba


def test_hud_exclusion_and_classification() -> None:
    assert should_exclude_hud_or_non_texture("textures/icon_item_static/gSwordTex")
    assert should_exclude_hud_or_non_texture("textures/nes_font_static/gFontA")
    assert should_exclude_hud_or_non_texture("textures/message_static/gMsgBox")
    assert should_exclude_hud_or_non_texture("objects/gameplay_keep/gInterfaceBarTex")
    assert should_exclude_hud_or_non_texture("textures/kaleido_static/gKaleidoTex")
    assert should_exclude_hud_or_non_texture("scenes/spot04/spot04_sceneTLUT_0010", is_tlut=False)
    assert should_exclude_hud_or_non_texture("objects/object_du/gDaruniaTLUT_7AF8", is_tlut=False)
    assert not should_exclude_hud_or_non_texture("objects/object_nb/gNabooruFingersPalmSideTex")
    assert not should_exclude_hud_or_non_texture("scenes/shared/spot04_scene/gGrassGroundTex")

    assert classify_resource("scenes/nonmq/HIDAN_scene/gStoneWallTex").category == "stone"
    assert classify_resource("objects/gameplay_keep/gWoodenDoorTex").category == "wood"
    assert classify_resource("objects/gameplay_keep/gMetalShieldTex").category == "metal"
    assert classify_resource("scenes/nonmq/MIZUsin_scene/gWaterSurfaceTex").category == "water"
    assert classify_resource("objects/object_fire/gFlameCoreTex").category == "emissive"
    assert classify_resource("scenes/shared/market_alley_scene/market_alley_room_0Background_0001", is_obgi=True).category == "bgjpeg"


def test_alpha_border_color_bleed_and_npot_pot_rounding() -> None:
    img = np.zeros((16, 16, 4), dtype=np.uint8)
    # Opaque green leaf patch in center with zero-alpha black surrounding
    img[4:12, 4:12] = [30, 180, 40, 255]
    bled = bleed_alpha_rgb(img)
    assert tuple(bled[3, 4, :3]) == (30, 180, 40)
    assert bled[3, 4, 3] == 0

    up = upscale_rgba(img, scale=4, is_bgjpeg=False, max_dim=1024)
    assert up.shape == (64, 64, 4)
    # Even upscaled border transparent pixels remain green-bled instead of black!
    trans = up[:, :, 3] == 0
    assert np.any(trans)
    assert up[trans, 1].mean() > 140.0

    # Rare non-POT 3D sprite 32x24 snaps cleanly to POT
    weird = np.full((24, 32, 4), 200, dtype=np.uint8)
    weird_up = upscale_rgba(weird, scale=4, is_bgjpeg=False, max_dim=1024)
    h, w, _ = weird_up.shape
    assert (w & (w - 1)) == 0 and (h & (h - 1)) == 0


def test_bgjpeg_320x240_to_1280x960() -> None:
    src = np.full((240, 320, 4), 120, dtype=np.uint8)
    src[:, :160, 0] = 200
    src[:, :, 3] = 255
    out = upscale_rgba(src, scale=4, is_bgjpeg=True, max_dim=2048)
    assert out.shape == (960, 1280, 4)
    assert np.all(out[:, :, 3] == 255)


def test_directx_y_down_normal_convention_and_unit_mips() -> None:
    # Embossed white square plateau inside dark surround on a 64x64 texture
    tex = np.full((64, 64, 4), 30, dtype=np.uint8)
    tex[20:44, 20:44, :3] = 220
    tex[:, :, 3] = 255

    nrm = generate_normal_map_dx(tex, strength=2.0)
    mips = generate_normal_mipchain_dx(nrm)
    assert len(mips) == 7  # 64,32,16,8,4,2,1

    # Left slope (rising X at col ~20): faces LEFT (-X) -> R < 128
    assert nrm[32, 20, 0] < 120
    # Right slope (falling X at col ~44): faces RIGHT (+X) -> R > 128
    assert nrm[32, 44, 0] > 135
    # Top slope (rising height along +y at row ~20): faces UP (-y) -> DirectX Y-down G < 128
    assert nrm[20, 32, 1] < 120
    # Bottom slope (falling height along +y at row ~44): faces DOWN (+y) -> DirectX Y-down G > 128
    assert nrm[44, 32, 1] > 135

    for mip in mips:
        vec = (mip[:, :, :3].astype(np.float32) / 255.0) * 2.0 - 1.0
        norms = np.sqrt(np.sum(vec * vec, axis=2))
        assert float(norms.min()) >= 0.85
        assert float(norms.max()) <= 1.15
        assert float(vec[:, :, 2].mean()) > 0.0


def test_pbr_emissive_gating_and_orm_coherence() -> None:
    stone_tex = np.full((32, 32, 4), 120, dtype=np.uint8)
    stone_tex[:, :, 3] = 255
    stone_pbr = synthesize_pbr_set(stone_tex, classify_resource("scenes/HIDAN/stoneWall"))
    assert stone_pbr.emissive_mips is None
    assert stone_pbr.roughness_mips[0][:, :, 0].mean() > 140  # Stone is matte/rough
    assert stone_pbr.roughness_mips[0][:, :, 1].max() == 0    # Non-metallic

    metal_pbr = synthesize_pbr_set(stone_tex, classify_resource("objects/shieldMetal"))
    assert metal_pbr.emissive_mips is None
    assert metal_pbr.roughness_mips[0][:, :, 1].mean() > 140  # Metallic G high
    assert metal_pbr.roughness_mips[0][:, :, 0].mean() < 130  # Smooth metal

    flame_tex = np.zeros((32, 32, 4), dtype=np.uint8)
    flame_tex[:, :, :] = [255, 190, 40, 255]
    flame_pbr = synthesize_pbr_set(flame_tex, classify_resource("objects/object_fire/gFlameTex"))
    assert flame_pbr.emissive_mips is not None
    assert len(flame_pbr.emissive_mips) == 6
    assert flame_pbr.emissive_mips[0][:, :, 0].max() > 180
