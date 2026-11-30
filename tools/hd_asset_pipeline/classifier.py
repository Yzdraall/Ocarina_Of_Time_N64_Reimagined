"""HUD exclusion filter and heuristic PBR material classifier for OoT resources."""

from __future__ import annotations

import dataclasses
import re
from typing import Optional

import numpy as np

CATEGORIES = (
    "stone",
    "wood",
    "grass",
    "metal",
    "water",
    "emissive",
    "character",
    "bgjpeg",
    "generic",
)

# Paths / prefixes belonging strictly to 2D HUD, menus, fonts, title cards, or palettes.
# Never modify or override HUD sprites so Pixel-Exact 2D stays crisp.
_HUD_PATH_TOKENS = (
    "interface",
    "icon_item",
    "nes_font",
    "kanji",
    "message_static",
    "kaleido",
    "do_action_static",
    "parameter_static",
    "map_i_static",
    "map_name_static",
    "map_48x85_static",
    "map_grand_static",
    "title_static",
    "nintendo_rogo_static",
    "_pal_static",
)

_HUD_BASENAME_RE = re.compile(
    r"(tlut|_pal(?:$|_)|palette|cursor|button|font|hud|subscreen|gameover|file_sel|title_card|"
    r"do_action|ammo_digit|heart_icon|magic_meter|pause_)",
    re.IGNORECASE,
)

# Ordered keyword heuristics (specific -> general)
_KEYWORD_RULES = (
    (
        "emissive",
        re.compile(
            r"(fire|flame|lava|magma|torch|syokudai|flare|glow|navi|fairy|magic|mjin|"
            r"crystal|triforce|beam|ray|spark|erupc|explosion|lamp|lantern|ember|light|"
            r"sun_logo|holy|eff_flash|eff_crystal|eff_fire|eff_star|warp|flash)",
            re.IGNORECASE,
        ),
    ),
    (
        "water",
        re.compile(
            r"(water|mizu|river|lake|ice|frozen|fountain|waterfall|pond|pool|wave|"
            r"siofuki|stream|aqua|cascade|iceberg|frost)",
            re.IGNORECASE,
        ),
    ),
    (
        "metal",
        re.compile(
            r"(metal|iron|steel|gold|silver|bronze|brass|shield|sword|blade|mirror|"
            r"chain|grate|cage|bars|armor|armour|helmet|gate|key|anvil|gear|crown|"
            r"medallion|medal|gong|hammer|hookshot|switch|rust|spike|pot_gold)",
            re.IGNORECASE,
        ),
    ),
    (
        "wood",
        re.compile(
            r"(wood|plank|log|board|door|chest|box|barrel|kibako|crate|table|fence|"
            r"sign|kanban|bridge|raft|boat|roof|ladder|shelf|bed|chair|dekustick|"
            r"branch|stump|bark)",
            re.IGNORECASE,
        ),
    ),
    (
        "grass",
        re.compile(
            r"(grass|leaf|leaves|foliage|bush|kusa|ivy|vine|moss|shrub|flower|"
            r"clover|fern|lawn|meadow|turf|dirt|soil|mud|sand|herb|plant|root)",
            re.IGNORECASE,
        ),
    ),
    (
        "stone",
        re.compile(
            r"(stone|rock|brick|wall|cobble|floor|tile|pillar|statue|temple|"
            r"cliff|crag|stair|step|pave|ground|flagstone|column|marble|granite|"
            r"slate|masonry|block|pedestal|altar|arch|slab|boulder|mountain|road|path|"
            r"hidan|mizusin|ganon|jya|ydan|bdan|ddan|haka)",
            re.IGNORECASE,
        ),
    ),
    (
        "character",
        re.compile(
            r"(link_|object_human|object_zl|object_ma|object_md|object_sa|object_im|"
            r"object_ta|object_du|object_ru|object_ka|object_nb|object_gnd|object_zf|"
            r"object_rd|object_st|object_sk|object_ik|object_ge|object_gr|object_os|"
            r"skin|face|eye|mouth|hair|tunic|boot|glove|cap|hat|cloth|fabric|cape|"
            r"feather|scale|wing|hornet|horse|cow|dog|cucco|niw|fish)",
            re.IGNORECASE,
        ),
    ),
)


@dataclasses.dataclass(frozen=True)
class MaterialProfile:
    category: str
    roughness_min: float
    roughness_max: float
    metallic: float
    normal_strength: float
    ao_strength: float
    allow_emissive: bool
    emissive_threshold: float = 0.68
    emissive_boost: float = 1.0


MATERIAL_PROFILES = {
    "stone": MaterialProfile("stone", 0.60, 0.94, 0.0, 1.15, 0.70, False),
    "wood": MaterialProfile("wood", 0.54, 0.86, 0.0, 1.05, 0.65, False),
    "grass": MaterialProfile("grass", 0.64, 0.96, 0.0, 0.95, 0.60, False),
    "metal": MaterialProfile("metal", 0.16, 0.48, 0.85, 0.95, 0.55, False),
    "water": MaterialProfile("water", 0.05, 0.26, 0.0, 0.55, 0.20, False),
    "emissive": MaterialProfile("emissive", 0.35, 0.75, 0.0, 0.65, 0.30, True, 0.58, 1.15),
    "character": MaterialProfile("character", 0.50, 0.82, 0.0, 0.65, 0.45, False),
    "bgjpeg": MaterialProfile("bgjpeg", 0.80, 0.96, 0.0, 0.18, 0.25, False),
    "generic": MaterialProfile("generic", 0.50, 0.86, 0.0, 0.85, 0.50, False),
}


def should_exclude_hud_or_non_texture(resource_path: str, is_tlut: bool = False) -> bool:
    """Return True if resource is a HUD sprite, font, menu asset, or palette TLUT."""
    if is_tlut:
        return True
    norm = resource_path.replace("\\", "/").lower()
    for token in _HUD_PATH_TOKENS:
        if token in norm:
            return True
    base = norm.rsplit("/", 1)[-1]
    if _HUD_BASENAME_RE.search(base):
        return True
    # Note: title logo / nintendo / map graphics sometimes live outside textures/ under scenes or misc
    if norm.startswith(("misc/", "fonts/", "presets/", "textures/item", "textures/icon", "textures/map")):
        return True
    return False


def is_bgjpeg_resource(resource_path: str, is_obgi: bool = False) -> bool:
    """Identify pre-rendered scene backdrop resources (OBGI 320x240 JPEG or vr_*VR_static)."""
    if is_obgi:
        return True
    low = resource_path.lower()
    return ("background_" in low) or ("/vr_" in low and "bgtex" in low)


def classify_resource(
    resource_path: str,
    rgba: Optional[np.ndarray] = None,
    is_obgi: bool = False,
) -> MaterialProfile:
    """Classify a decoded OoT texture into a coherent PBR material family."""
    if is_bgjpeg_resource(resource_path, is_obgi=is_obgi):
        return MATERIAL_PROFILES["bgjpeg"]

    low = resource_path.lower()
    for cat, pattern in _KEYWORD_RULES:
        if pattern.search(low):
            return MATERIAL_PROFILES[cat]

    # Scene folder context fallback when generic texture name is an offset like HIDAN_room_0Tex_005CF0
    if "/spot04_scene/" in low or "/spot00_scene/" in low:
        # Check RGB color content to distinguish green foliage/grass vs rocky paths/wood
        if rgba is not None:
            cat = _classify_by_color(rgba, outdoor=True)
            return MATERIAL_PROFILES[cat]
        return MATERIAL_PROFILES["grass"]

    if "/hidan_scene/" in low or "/ganon" in low or "/mizusin_scene/" in low:
        if rgba is not None:
            cat = _classify_by_color(rgba, outdoor=False)
            return MATERIAL_PROFILES[cat]
        return MATERIAL_PROFILES["water" if "/mizusin_scene/" in low else "stone"]

    if "/market_" in low or "/entra" in low:
        if rgba is not None:
            cat = _classify_by_color(rgba, outdoor=False)
            return MATERIAL_PROFILES[cat]
        return MATERIAL_PROFILES["stone"]

    if low.startswith("objects/object_"):
        return MATERIAL_PROFILES["character"]

    if rgba is not None:
        cat = _classify_by_color(rgba, outdoor=False)
        return MATERIAL_PROFILES[cat]

    return MATERIAL_PROFILES["generic"]


def _classify_by_color(rgba: np.ndarray, outdoor: bool) -> str:
    """Content-aware fallback classification using color stats of opaque pixels."""
    alpha = rgba[:, :, 3]
    mask = alpha > 24
    if not np.any(mask):
        return "generic"
    rgb = rgba[:, :, :3][mask].astype(np.float32) / 255.0
    mean_r, mean_g, mean_b = rgb[:, 0].mean(), rgb[:, 1].mean(), rgb[:, 2].mean()
    luma = 0.2126 * rgb[:, 0] + 0.7152 * rgb[:, 1] + 0.0722 * rgb[:, 2]
    max_c = rgb.max(axis=1)
    min_c = rgb.min(axis=1)
    sat = np.where(max_c > 1e-4, (max_c - min_c) / np.maximum(max_c, 1e-4), 0.0)

    # Hot glowing flame/lava detection: high average saturation in red/orange/yellow and bright core
    hot = ((rgb[:, 0] > 0.72) & (rgb[:, 0] > rgb[:, 2] + 0.30) & (luma > 0.45)).mean()
    if hot > 0.35 and sat.mean() > 0.45:
        return "emissive"

    # Foliage / grass detection: green dominant
    if mean_g > mean_r * 1.12 and mean_g > mean_b * 1.15:
        return "grass"

    # Water / ice detection: blue/cyan dominant
    if mean_b > mean_r * 1.18 and mean_b >= mean_g * 0.95 and sat.mean() > 0.18:
        return "water"

    # Warm brown wooden tones
    if mean_r > mean_g * 1.12 and mean_g > mean_b * 1.25 and luma.mean() < 0.65 and not outdoor:
        return "wood"

    # Desaturated rocky/masonry tones
    if sat.mean() < 0.22:
        return "stone"

    return "stone" if not outdoor else "grass"
