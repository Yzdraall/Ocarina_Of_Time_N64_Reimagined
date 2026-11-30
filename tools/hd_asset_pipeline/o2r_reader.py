"""Shipwright/Torch O2R (ZIP) archive reader, CRC64 resolver, Display List walker, and scene graph tracer."""

from __future__ import annotations

import collections
import dataclasses
import pathlib
import struct
import zipfile
from typing import Dict, Iterable, List, Optional, Set, Tuple

from .texture_decoder import OtexHeader, TextureType

OTR_HEADER_SIZE = 64

MAGIC_OTEX = b"XETO"  # 0x4F544558 LE
MAGIC_OBGI = b"IGBO"  # 0x4F424749 LE
MAGIC_TLDO = b"TLDO"  # 0x4F444C54 BE/LE tag seen verbatim as b'TLDO' in oot.o2r
MAGIC_MORO = b"MORO"

# SceneCommandID values from external/Shipwright/soh/soh/resource/type/scenecommand/SceneCommand.h
CMD_SET_START_POS_LIST = 0x00
CMD_SET_ACTOR_LIST = 0x01
CMD_SET_CS_CAMERA = 0x02
CMD_SET_COLLISION_HEADER = 0x03
CMD_SET_ROOM_LIST = 0x04
CMD_SET_WIND = 0x05
CMD_SET_ENTRANCE_LIST = 0x06
CMD_SET_SPECIAL_OBJECTS = 0x07
CMD_SET_ROOM_BEHAVIOR = 0x08
CMD_UNUSED_09 = 0x09
CMD_SET_MESH = 0x0A
CMD_SET_OBJECT_LIST = 0x0B
CMD_SET_LIGHT_LIST = 0x0C
CMD_SET_PATHWAYS = 0x0D
CMD_SET_TRANSITION_ACTOR_LIST = 0x0E
CMD_SET_LIGHTING_SETTINGS = 0x0F
CMD_SET_TIME_SETTINGS = 0x10
CMD_SET_SKYBOX_SETTINGS = 0x11
CMD_SET_SKYBOX_MODIFIER = 0x12
CMD_SET_EXIT_LIST = 0x13
CMD_END_MARKER = 0x14
CMD_SET_SOUND_SETTINGS = 0x15
CMD_SET_ECHO_SETTINGS = 0x16
CMD_SET_CUTSCENES = 0x17
CMD_SET_ALTERNATE_HEADERS = 0x18
CMD_SET_CAMERA_SETTINGS = 0x19

# Object ID -> segment name from soh/include/tables/object_table.h (0x0000..0x0191)
OBJECT_TABLE: Dict[int, str] = {
    0x0001: "gameplay_keep", 0x0002: "gameplay_field_keep", 0x0003: "gameplay_dangeon_keep",
    0x0006: "object_human", 0x0007: "object_okuta", 0x0008: "object_crow", 0x0009: "object_poh",
    0x000A: "object_dy_obj", 0x000B: "object_wallmaster", 0x000C: "object_dodongo", 0x000D: "object_firefly",
    0x000E: "object_box", 0x000F: "object_fire", 0x0012: "object_bubble", 0x0013: "object_niw",
    0x0014: "object_link_boy", 0x0015: "object_link_child", 0x0016: "object_tite", 0x0017: "object_reeba",
    0x0018: "object_peehat", 0x0019: "object_kingdodongo", 0x001A: "object_horse", 0x001B: "object_zf",
    0x001C: "object_goma", 0x001D: "object_zl1", 0x001E: "object_gol", 0x001F: "object_dodojr",
    0x0020: "object_torch2", 0x0021: "object_bl", 0x0022: "object_tp", 0x0023: "object_oA1",
    0x0024: "object_st", 0x0025: "object_bw", 0x0026: "object_ei", 0x0027: "object_horse_normal",
    0x0028: "object_oB1", 0x0029: "object_o_anime", 0x002A: "object_spot04_objects", 0x002B: "object_ddan_objects",
    0x002C: "object_hidan_objects", 0x002D: "object_horse_ganon", 0x002E: "object_oA2", 0x002F: "object_spot00_objects",
    0x0030: "object_mb", 0x0031: "object_bombf", 0x0032: "object_sk2", 0x0033: "object_oE1",
    0x0034: "object_oE_anime", 0x0035: "object_oE2", 0x0036: "object_ydan_objects", 0x0037: "object_gnd",
    0x0038: "object_am", 0x0039: "object_dekubaba", 0x003B: "object_oA3", 0x003C: "object_oA4",
    0x003D: "object_oA5", 0x003E: "object_oA6", 0x003F: "object_oA7", 0x0040: "object_jj",
    0x0041: "object_oA8", 0x0042: "object_oA9", 0x0043: "object_oB2", 0x0044: "object_oB3",
    0x0045: "object_oB4", 0x0046: "object_horse_zelda", 0x0047: "object_opening_demo1", 0x0048: "object_warp1",
    0x0049: "object_b_heart", 0x004A: "object_dekunuts", 0x004B: "object_oE3", 0x004C: "object_oE4",
    0x004D: "object_menkuri_objects", 0x004E: "object_oE5", 0x004F: "object_oE6", 0x0050: "object_oE7",
    0x0051: "object_oE8", 0x0052: "object_oE9", 0x0053: "object_oE10", 0x0054: "object_oE11",
    0x0055: "object_oE12", 0x0056: "object_vali", 0x0057: "object_oA10", 0x0058: "object_oA11",
    0x0059: "object_mizu_objects", 0x005A: "object_fhg", 0x005B: "object_ossan", 0x005C: "object_mori_hineri1",
    0x005D: "object_Bb", 0x005E: "object_toki_objects", 0x005F: "object_yukabyun", 0x0060: "object_zl2",
    0x0061: "object_mjin", 0x0062: "object_mjin_flash", 0x0063: "object_mjin_dark", 0x0064: "object_mjin_flame",
    0x0065: "object_mjin_ice", 0x0066: "object_mjin_soul", 0x0067: "object_mjin_wind", 0x0068: "object_mjin_oka",
    0x0069: "object_haka_objects", 0x006A: "object_spot06_objects", 0x006B: "object_ice_objects",
    0x006C: "object_relay_objects", 0x006D: "object_po_field", 0x006E: "object_po_composer",
    0x006F: "object_mori_hineri1a", 0x0070: "object_mori_hineri2", 0x0071: "object_mori_hineri2a",
    0x0072: "object_mori_objects", 0x0073: "object_mori_tex", 0x0074: "object_spot08_obj",
    0x0075: "object_warp2", 0x0076: "object_hata", 0x0077: "object_bird", 0x007C: "object_wood02",
    0x0081: "object_lightbox", 0x0082: "object_pu_box", 0x0085: "object_trap", 0x0086: "object_vase",
    0x0087: "object_im", 0x0088: "object_ta", 0x0089: "object_tk", 0x008A: "object_xc",
    0x008B: "object_vm", 0x008C: "object_bv", 0x008D: "object_hakach_objects", 0x008E: "object_efc_crystal_light",
    0x008F: "object_efc_fire_ball", 0x0090: "object_efc_flash", 0x0091: "object_efc_lgt_shower",
    0x0092: "object_efc_star_field", 0x0093: "object_god_lgt", 0x0094: "object_light_ring",
    0x0095: "object_triforce_spot", 0x0096: "object_bdan_objects", 0x0097: "object_sd", 0x0098: "object_rd",
    0x0099: "object_po_sisters", 0x009A: "object_heavy_object", 0x009B: "object_gndd", 0x009C: "object_fd",
    0x009D: "object_du", 0x009E: "object_fw", 0x009F: "object_medal", 0x00A0: "object_horse_link_child",
    0x00A1: "object_spot02_objects", 0x00A2: "object_haka", 0x00A3: "object_ru1", 0x00A4: "object_syokudai",
    0x00A5: "object_fd2", 0x00A6: "object_dh", 0x00A7: "object_rl", 0x00A8: "object_efc_tw",
    0x00A9: "object_demo_tre_lgt", 0x00AA: "object_gi_key", 0x00AB: "object_mir_ray", 0x00AC: "object_brob",
    0x00AD: "object_gi_jewel", 0x00AE: "object_spot09_obj", 0x00AF: "object_spot18_obj", 0x00B0: "object_bdoor",
    0x00B1: "object_spot17_obj", 0x00B2: "object_shop_dungen", 0x00B3: "object_nb", 0x00B4: "object_mo",
    0x00B5: "object_sb", 0x00B6: "object_gi_melody", 0x00B7: "object_gi_heart", 0x00B8: "object_gi_compass",
    0x00B9: "object_gi_bosskey", 0x00BA: "object_gi_medal", 0x00BB: "object_gi_nuts", 0x00BC: "object_sa",
    0x00BD: "object_gi_hearts", 0x00BE: "object_gi_arrowcase", 0x00BF: "object_gi_bombpouch", 0x00C0: "object_in",
    0x00C1: "object_tr", 0x00C2: "object_spot16_obj", 0x00C3: "object_oE1s", 0x00C4: "object_oE4s",
    0x00C5: "object_os_anime", 0x00C6: "object_gi_bottle", 0x00C7: "object_gi_stick", 0x00C8: "object_gi_map",
    0x00C9: "object_oF1d_map", 0x00CA: "object_ru2", 0x00CB: "object_gi_shield_1", 0x00CC: "object_dekujr",
    0x00CD: "object_gi_magicpot", 0x00CE: "object_gi_bomb_1", 0x00CF: "object_oF1s", 0x00D0: "object_ma2",
    0x00D1: "object_gi_purse", 0x00D2: "object_hni", 0x00D3: "object_tw", 0x00D4: "object_rr",
    0x00D5: "object_bxa", 0x00D6: "object_anubice", 0x00D7: "object_gi_gerudo", 0x00D8: "object_gi_arrow",
    0x00D9: "object_gi_bomb_2", 0x00DA: "object_gi_egg", 0x00DB: "object_gi_scale", 0x00DC: "object_gi_shield_2",
    0x00DD: "object_gi_hookshot", 0x00DE: "object_gi_ocarina", 0x00DF: "object_gi_milk", 0x00E0: "object_ma1",
    0x00E1: "object_ganon", 0x00E2: "object_sst", 0x00E5: "object_ny", 0x00E6: "object_fr",
    0x00E7: "object_gi_pachinko", 0x00E8: "object_gi_boomerang", 0x00E9: "object_gi_bow", 0x00EA: "object_gi_glasses",
    0x00EB: "object_gi_liquid", 0x00EC: "object_ani", 0x00ED: "object_demo_6k", 0x00EE: "object_gi_shield_3",
    0x00EF: "object_gi_letter", 0x00F0: "object_spot15_obj", 0x00F1: "object_jya_obj", 0x00F2: "object_gi_clothes",
    0x00F3: "object_gi_bean", 0x00F4: "object_gi_fish", 0x00F5: "object_gi_saw", 0x00F6: "object_gi_hammer",
    0x00F7: "object_gi_grass", 0x00F8: "object_gi_longsword", 0x00F9: "object_spot01_objects", 0x00FB: "object_md",
    0x00FC: "object_km1", 0x00FD: "object_kw1", 0x00FE: "object_zo", 0x00FF: "object_kz",
    0x0100: "object_umajump", 0x0101: "object_masterkokiri", 0x0102: "object_masterkokirihead",
    0x0103: "object_mastergolon", 0x0104: "object_masterzoora", 0x0105: "object_aob", 0x0106: "object_ik",
    0x0107: "object_ahg", 0x0108: "object_cne", 0x0109: "object_gi_niwatori", 0x010A: "object_skj",
    0x010B: "object_gi_bottle_letter", 0x010C: "object_bji", 0x010D: "object_bba", 0x010E: "object_gi_ocarina_0",
    0x010F: "object_ds", 0x0110: "object_ane", 0x0111: "object_boj", 0x0112: "object_spot03_object",
    0x0113: "object_spot07_object", 0x0114: "object_fz", 0x0115: "object_bob", 0x0116: "object_ge1",
    0x0117: "object_yabusame_point", 0x0118: "object_gi_boots_2", 0x0119: "object_gi_seed",
    0x011A: "object_gnd_magic", 0x011B: "object_d_elevator", 0x011C: "object_d_hsblock", 0x011D: "object_d_lift",
    0x011E: "object_mamenoki", 0x011F: "object_goroiwa", 0x0121: "object_toryo", 0x0122: "object_daiku",
    0x0124: "object_nwc", 0x0125: "object_blkobj", 0x0126: "object_gm", 0x0127: "object_ms",
    0x0128: "object_hs", 0x0129: "object_ingate", 0x012A: "object_lightswitch", 0x012B: "object_kusa",
    0x012C: "object_tsubo", 0x012D: "object_gi_gloves", 0x012E: "object_gi_coin", 0x012F: "object_kanban",
    0x0130: "object_gjyo_objects", 0x0131: "object_owl", 0x0132: "object_mk", 0x0133: "object_fu",
    0x0134: "object_gi_ki_tan_mask", 0x0135: "object_gi_redead_mask", 0x0136: "object_gi_skj_mask",
    0x0137: "object_gi_rabit_mask", 0x0138: "object_gi_truth_mask", 0x0139: "object_ganon_objects",
    0x013A: "object_siofuki", 0x013B: "object_stream", 0x013C: "object_mm", 0x013D: "object_fa",
    0x013E: "object_os", 0x013F: "object_gi_eye_lotion", 0x0140: "object_gi_powder",
    0x0141: "object_gi_mushroom", 0x0142: "object_gi_ticketstone", 0x0143: "object_gi_brokensword",
    0x0144: "object_js", 0x0145: "object_cs", 0x0146: "object_gi_prescription", 0x0147: "object_gi_bracelet",
    0x0148: "object_gi_soldout", 0x0149: "object_gi_frog", 0x014A: "object_mag", 0x014B: "object_door_gerudo",
    0x014C: "object_gt", 0x014D: "object_efc_erupc", 0x014E: "object_zl2_anime1", 0x014F: "object_zl2_anime2",
    0x0150: "object_gi_golonmask", 0x0151: "object_gi_zoramask", 0x0152: "object_gi_gerudomask",
    0x0153: "object_ganon2", 0x0154: "object_ka", 0x0155: "object_ts", 0x0156: "object_zg",
    0x0157: "object_gi_hoverboots", 0x0158: "object_gi_m_arrow", 0x0159: "object_ds2", 0x015A: "object_ec",
    0x015B: "object_fish", 0x015C: "object_gi_sutaru", 0x015D: "object_gi_goddess", 0x015E: "object_ssh",
    0x015F: "object_bigokuta", 0x0160: "object_bg", 0x0161: "object_spot05_objects",
    0x0162: "object_spot12_obj", 0x0163: "object_bombiwa", 0x0164: "object_hintnuts", 0x0165: "object_rs",
    0x0166: "object_spot00_break", 0x0167: "object_gla", 0x0168: "object_shopnuts", 0x0169: "object_geldb",
    0x016A: "object_gr", 0x016B: "object_dog", 0x016C: "object_jya_iron", 0x016D: "object_jya_door",
    0x016F: "object_spot11_obj", 0x0170: "object_kibako2", 0x0171: "object_dns", 0x0172: "object_dnk",
    0x0173: "object_gi_fire", 0x0174: "object_gi_insect", 0x0175: "object_gi_butterfly",
    0x0176: "object_gi_ghost", 0x0177: "object_gi_soul", 0x0178: "object_bowl", 0x0179: "object_demo_kekkai",
    0x017A: "object_efc_doughnut", 0x017B: "object_gi_dekupouch", 0x017C: "object_ganon_anime1",
    0x017D: "object_ganon_anime2", 0x017E: "object_ganon_anime3", 0x017F: "object_gi_rupy",
    0x0180: "object_spot01_matoya", 0x0181: "object_spot01_matoyab", 0x0182: "object_mu", 0x0183: "object_wf",
    0x0184: "object_skb", 0x0185: "object_gj", 0x0186: "object_geff", 0x0187: "object_haka_door",
    0x0188: "object_gs", 0x0189: "object_ps", 0x018A: "object_bwall", 0x018B: "object_cow",
    0x018C: "object_cob", 0x018D: "object_gi_sword_1", 0x018E: "object_door_killer", 0x018F: "object_ouke_haka",
    0x0190: "object_timeblock", 0x0191: "object_zl4",
}

SCENES6_ROOT_SCENES: Tuple[str, ...] = (
    "spot04_scene",        # Kokiri Forest
    "spot00_scene",        # Hyrule Field
    "market_day_scene",    # Market Day
    "market_night_scene",  # Market Night
    "market_alley_scene",  # Back Alley Day (Ruelle)
    "market_alley_n_scene",# Back Alley Night (Ruelle)
    "entra_scene",         # Market Entrance Day
    "entra_n_scene",       # Market Entrance Night
    "alley_shop_scene",    # Bombchu / Potion Shop in Ruelle
    "HIDAN_scene",         # Fire Temple
    "MIZUsin_scene",       # Water Temple
    "ganontika_scene",     # Inside Ganon's Castle
    "ganon_scene",         # Ganon's Tower
    "ganon_tou_scene",     # Outside Ganon's Castle
)

SCENES6_ALWAYS_OBJECTS: Tuple[str, ...] = (
    "gameplay_keep",
    "gameplay_field_keep",
    "gameplay_dangeon_keep",
    "object_link_boy",
    "object_link_child",
)

SCENES6_ALWAYS_VR_DIRS: Tuple[str, ...] = (
    "vr_MDVR_static",
    "vr_MNVR_static",
    "vr_ALVR_static",
    "vr_fine0_static",
    "vr_fine1_static",
    "vr_fine2_static",
    "vr_fine3_static",
    "vr_cloud0_static",
    "vr_cloud1_static",
    "vr_cloud2_static",
    "vr_cloud3_static",
    "vr_holy0_static",
    "vr_holy1_static",
)


def _build_crc64_table() -> Tuple[int, ...]:
    poly = 0x42F0E1EBA9EA3693
    table = []
    for i in range(256):
        c = i << 56
        for _ in range(8):
            c = (((c << 1) ^ poly) if (c & (1 << 63)) else (c << 1)) & 0xFFFFFFFFFFFFFFFF
        table.append(c)
    return tuple(table)


_CRC64_TABLE = _build_crc64_table()


def crc64_str(path: str) -> int:
    """Compute Shipwright's exact non-inverted CRC64 hash (StrHash64.cpp::CRC64)."""
    crc = 0xFFFFFFFFFFFFFFFF
    for b in path.encode("utf-8"):
        crc = (_CRC64_TABLE[((crc >> 56) ^ b) & 0xFF] ^ (crc << 8)) & 0xFFFFFFFFFFFFFFFF
    return crc


def normalize_resource_path(path: str) -> str:
    """Normalize an O2R resource path cleanly without leading slash, __OTR__ or alt/ prefix."""
    p = path.replace("\\", "/").strip().lstrip("/")
    if p.startswith("__OTR__"):
        p = p[7:].lstrip("/")
    if p.startswith("alt/"):
        p = p[4:]
    return p


def parse_otr_header(data: bytes) -> Optional[Tuple[int, bytes, int, int]]:
    """Parse Shipwright 64-byte OTR resource header -> (endianness, magic4, version, id64)."""
    if len(data) < OTR_HEADER_SIZE:
        return None
    endian = data[0]
    if endian not in (0, 1):
        return None
    end_ch = "<" if endian == 0 else ">"
    magic = data[4:8]
    version = struct.unpack_from(f"{end_ch}I", data, 8)[0]
    res_id = struct.unpack_from(f"{end_ch}Q", data, 12)[0]
    return endian, magic, version, res_id


def parse_otex_body(path: str, data: bytes, endian: int, version: int) -> Optional[OtexHeader]:
    """Parse OTEX binary payload at offset 64 into OtexHeader."""
    end_ch = "<" if endian == 0 else ">"
    pos = OTR_HEADER_SIZE
    if version == 0:
        if len(data) < pos + 16:
            return None
        tex_type_val, width, height, img_size = struct.unpack_from(f"{end_ch}IIII", data, pos)
        pos += 16
        flags = 0
        h_scale = 1.0
        v_scale = 1.0
    elif version == 1:
        if len(data) < pos + 28:
            return None
        tex_type_val, width, height, flags, h_scale, v_scale, img_size = struct.unpack_from(
            f"{end_ch}IIIIffI", data, pos
        )
        pos += 28
    else:
        return None

    try:
        tex_type = TextureType(tex_type_val)
    except ValueError:
        return None

    img_data = data[pos : pos + img_size]
    return OtexHeader(
        path=path,
        tex_type=tex_type,
        width=width,
        height=height,
        flags=flags,
        h_byte_scale=h_scale,
        v_pixel_scale=v_scale,
        image_data=img_data,
        version=version,
    )


def parse_obgi_body(data: bytes, endian: int) -> Optional[bytes]:
    """Extract OBGI payload bytes starting after uint32 dataSize at offset 64."""
    end_ch = "<" if endian == 0 else ">"
    if len(data) < OTR_HEADER_SIZE + 4:
        return None
    size = struct.unpack_from(f"{end_ch}I", data, OTR_HEADER_SIZE)[0]
    pos = OTR_HEADER_SIZE + 4
    if pos + size > len(data):
        return data[pos:]
    return data[pos : pos + size]


class _BinReader:
    """Minimal Shipwright BinaryReader equivalent for MORO Scene/Room command streams."""

    def __init__(self, data: bytes, pos: int = OTR_HEADER_SIZE, endian: int = 0) -> None:
        self.data = data
        self.pos = pos
        self.end = "<" if endian == 0 else ">"

    def remaining(self) -> int:
        return max(0, len(self.data) - self.pos)

    def _unpack(self, fmt: str) -> int:
        sz = struct.calcsize(fmt)
        if self.pos + sz > len(self.data):
            raise EOFError("Truncated MORO stream")
        val = struct.unpack_from(f"{self.end}{fmt}", self.data, self.pos)[0]
        self.pos += sz
        return val

    def u8(self) -> int:
        return self._unpack("B")

    def i8(self) -> int:
        return self._unpack("b")

    def u16(self) -> int:
        return self._unpack("H")

    def i16(self) -> int:
        return self._unpack("h")

    def u32(self) -> int:
        return self._unpack("I")

    def i32(self) -> int:
        return self._unpack("i")

    def skip(self, n: int) -> None:
        self.pos += n

    def read_str(self) -> str:
        n = self.i32()
        if n <= 0:
            return ""
        raw = self.data[self.pos : self.pos + n]
        self.pos += n
        return raw.decode("utf-8", errors="replace")


@dataclasses.dataclass
class MoroRefs:
    rooms: List[str] = dataclasses.field(default_factory=list)
    alt_headers: List[str] = dataclasses.field(default_factory=list)
    object_ids: List[int] = dataclasses.field(default_factory=list)
    special_object_id: int = 0
    bg_image_paths: List[str] = dataclasses.field(default_factory=list)
    dlist_paths: List[str] = dataclasses.field(default_factory=list)


def parse_moro_refs(data: bytes, endian: int) -> MoroRefs:
    """Extract rooms, alternate headers, object IDs, special objects, and meshes from a MORO blob."""
    refs = MoroRefs()
    r = _BinReader(data, OTR_HEADER_SIZE, endian)
    try:
        cmd_count = r.u32()
        for _ in range(cmd_count):
            if r.remaining() < 4:
                break
            cmd_id = r.i32()
            if cmd_id in (CMD_SET_START_POS_LIST, CMD_SET_ACTOR_LIST):
                n = r.u32()
                r.skip(n * 16)
            elif cmd_id == CMD_SET_CS_CAMERA:
                r.skip(5)
            elif cmd_id in (CMD_SET_COLLISION_HEADER, CMD_SET_CUTSCENES):
                _ = r.read_str()
            elif cmd_id == CMD_SET_ROOM_LIST:
                n = r.i32()
                for _i in range(max(0, n)):
                    p = normalize_resource_path(r.read_str())
                    r.skip(8)
                    if p:
                        refs.rooms.append(p)
            elif cmd_id == CMD_SET_WIND:
                r.skip(4)
            elif cmd_id == CMD_SET_ENTRANCE_LIST:
                n = r.u32()
                r.skip(n * 2)
            elif cmd_id == CMD_SET_SPECIAL_OBJECTS:
                _elf = r.i8()
                refs.special_object_id = r.i16()
            elif cmd_id == CMD_SET_ROOM_BEHAVIOR:
                r.skip(5)
            elif cmd_id == CMD_SET_MESH:
                _data_b = r.i8()
                mesh_type = r.i8()
                poly_num = 1 if mesh_type == 1 else r.i8()
                for _i in range(max(0, poly_num)):
                    if mesh_type == 0:
                        _pt = r.i8()
                        opa = normalize_resource_path(r.read_str())
                        xlu = normalize_resource_path(r.read_str())
                        if opa:
                            refs.dlist_paths.append(opa)
                        if xlu:
                            refs.dlist_paths.append(xlu)
                    elif mesh_type == 1:
                        _fmt = r.u8()
                        _s1 = r.read_str()
                        _s2 = r.read_str()
                        bg_cnt = r.u32()
                        for _j in range(bg_cnt):
                            r.skip(3)  # unk_00 (2) + id (1)
                            img_p = normalize_resource_path(r.read_str())
                            if img_p:
                                refs.bg_image_paths.append(img_p)
                            r.skip(18)  # unk_0C(4) + tlut(4) + w(2) + h(2) + fmt(1) + siz(1) + mode0(2) + tlutCount(2)
                        _pt = r.i8()
                        opa = normalize_resource_path(r.read_str())
                        xlu = normalize_resource_path(r.read_str())
                        if opa:
                            refs.dlist_paths.append(opa)
                        if xlu:
                            refs.dlist_paths.append(xlu)
                    elif mesh_type == 2:
                        r.skip(9)  # polyType(1) + Vec3s(6) + unk_06(2)
                        opa = normalize_resource_path(r.read_str())
                        xlu = normalize_resource_path(r.read_str())
                        if opa:
                            refs.dlist_paths.append(opa)
                        if xlu:
                            refs.dlist_paths.append(xlu)
                    else:
                        raise ValueError(f"Unknown SetMesh type {mesh_type}")
            elif cmd_id == CMD_SET_OBJECT_LIST:
                n = r.u32()
                for _i in range(n):
                    refs.object_ids.append(r.u16())
            elif cmd_id == CMD_SET_LIGHT_LIST:
                n = r.u32()
                r.skip(n * 13)
            elif cmd_id == CMD_SET_PATHWAYS:
                n = r.u32()
                for _i in range(n):
                    _ = r.read_str()
            elif cmd_id == CMD_SET_TRANSITION_ACTOR_LIST:
                n = r.u32()
                r.skip(n * 16)
            elif cmd_id == CMD_SET_LIGHTING_SETTINGS:
                n = r.i32()
                r.skip(max(0, n) * 22)
            elif cmd_id == CMD_SET_TIME_SETTINGS:
                r.skip(3)
            elif cmd_id == CMD_SET_SKYBOX_SETTINGS:
                r.skip(4)
            elif cmd_id == CMD_SET_SKYBOX_MODIFIER:
                r.skip(2)
            elif cmd_id == CMD_SET_EXIT_LIST:
                n = r.u32()
                r.skip(n * 2)
            elif cmd_id == CMD_END_MARKER:
                pass
            elif cmd_id == CMD_SET_SOUND_SETTINGS:
                r.skip(3)
            elif cmd_id == CMD_SET_ECHO_SETTINGS:
                r.skip(1)
            elif cmd_id == CMD_SET_ALTERNATE_HEADERS:
                n = r.u32()
                for _i in range(n):
                    ah = normalize_resource_path(r.read_str())
                    if ah:
                        refs.alt_headers.append(ah)
            elif cmd_id == CMD_SET_CAMERA_SETTINGS:
                r.skip(5)
            else:
                break
    except EOFError:
        pass
    return refs


class O2rRepository:
    """In-memory index over base oot.o2r + optional HD override .o2r packs."""

    def __init__(self, base_o2r_path: pathlib.Path, mod_o2r_paths: Iterable[pathlib.Path] = ()) -> None:
        self.base_o2r_path = base_o2r_path
        self.mod_o2r_paths = list(mod_o2r_paths)
        self.entries: Dict[str, Tuple[pathlib.Path, str]] = {}
        self.textures: Dict[str, OtexHeader] = {}
        self.backgrounds: Dict[str, bytes] = {}
        self.display_lists: Dict[str, Tuple[int, bytes]] = {}
        self.moros: Dict[str, Tuple[int, bytes]] = {}
        self.raw_image_mods: Dict[str, bytes] = {}
        self.hash_to_path: Dict[int, str] = {}
        self.ci_to_tluts: Dict[str, List[str]] = {}
        self.dl_to_textures: Dict[str, Set[str]] = collections.defaultdict(set)

    @classmethod
    def open_archives(
        cls,
        oot_o2r: pathlib.Path,
        mods_dir: Optional[pathlib.Path] = None,
    ) -> "O2rRepository":
        mod_archives: List[pathlib.Path] = []
        if mods_dir and mods_dir.is_dir():
            for p in sorted(mods_dir.iterdir()):
                if p.is_file() and p.suffix.lower() in (".o2r", ".otr"):
                    mod_archives.append(p)
        repo = cls(oot_o2r, mod_archives)
        repo._load_all()
        return repo

    def _load_all(self) -> None:
        archives = [self.base_o2r_path, *self.mod_o2r_paths]
        for arch in archives:
            if not arch.is_file():
                continue
            if not zipfile.is_zipfile(arch):
                raise ValueError(f"Archive '{arch}' is not a valid O2R (ZIP) container")
            with zipfile.ZipFile(arch, "r") as zf:
                for info in zf.infolist():
                    if info.is_dir():
                        continue
                    raw_name = info.filename
                    norm = normalize_resource_path(raw_name)
                    if (
                        not norm
                        or norm in ("portVersion", "version")
                        or norm.startswith(("audio/", "text/", "code/", "overlays/", "shaders/", "fonts/", "presets/"))
                        or norm.endswith(".meta")
                    ):
                        continue
                    payload = zf.read(raw_name)
                    self._ingest_entry(norm, arch, raw_name, payload)

        # Populate Shipwright CRC64 table (and stripped variants)
        for path in self.entries:
            self.hash_to_path[crc64_str(path)] = path
            self.hash_to_path[crc64_str("alt/" + path)] = path

        self._resolve_ci_tluts()

    def _ingest_entry(self, norm: str, arch: pathlib.Path, raw_name: str, payload: bytes) -> None:
        lower = norm.lower()
        if lower.endswith((".png", ".jpg", ".jpeg")):
            stem = norm.rsplit(".", 1)[0]
            self.entries[stem] = (arch, raw_name)
            self.raw_image_mods[stem] = payload
            return

        hdr = parse_otr_header(payload)
        if hdr is None:
            return
        endian, magic, version, _rid = hdr
        if magic not in (MAGIC_OTEX, MAGIC_OBGI, MAGIC_TLDO, MAGIC_MORO):
            return

        self.entries[norm] = (arch, raw_name)
        if magic == MAGIC_OTEX:
            parsed = parse_otex_body(norm, payload, endian, version)
            if parsed is not None:
                self.textures[norm] = parsed
                self.raw_image_mods.pop(norm, None)
        elif magic == MAGIC_OBGI:
            bg_data = parse_obgi_body(payload, endian)
            if bg_data is not None:
                self.backgrounds[norm] = bg_data
        elif magic == MAGIC_TLDO:
            self.display_lists[norm] = (endian, payload)
        elif magic == MAGIC_MORO:
            self.moros[norm] = (endian, payload)

    def _resolve_ci_tluts(self) -> None:
        """Walk TLDO Display Lists (including nested G_DL_OTR_HASH calls) to pair CI4/CI8 textures with TLUTs."""
        ci_paths = {p for p, t in self.textures.items() if t.tex_type in (TextureType.CI4, TextureType.CI8)}
        pair_votes: Dict[str, collections.Counter] = collections.defaultdict(collections.Counter)

        # Build adjacency for nested DLs and collect immediate TLUT state per DL
        # Walk iteratively with a small recursion stack so G_DL sharing parent TLUT propagates cleanly
        expanded_ops = {0x20, 0x31, 0x32, 0x33, 0x35, 0x36, 0x42}
        # Map from DL -> initial state when called (optional last_tlut), process top-level roots first
        called_dls: Set[str] = set()
        dl_calls: Dict[str, List[str]] = collections.defaultdict(list)

        for dl_path, (endian, data) in self.display_lists.items():
            end_ch = "<" if endian == 0 else ">"
            pos = OTR_HEADER_SIZE + 8  # skip ucode + 7-byte pad after header (8-byte aligned)
            while pos + 8 <= len(data):
                w0, _w1 = struct.unpack_from(f"{end_ch}II", data, pos)
                pos += 8
                op = (w0 >> 24) & 0xFF
                if op in expanded_ops:
                    if pos + 8 > len(data):
                        break
                    nw0, nw1 = struct.unpack_from(f"{end_ch}II", data, pos)
                    pos += 8
                    if op == 0x31:  # G_DL_OTR_HASH
                        target = self.hash_to_path.get((nw0 << 32) | nw1)
                        if target and target in self.display_lists:
                            dl_calls[dl_path].append(target)
                            called_dls.add(target)
                elif op == 0xDF:
                    break

        def walk_dl(dl_path: str, inherited_tlut: Optional[str], active_stack: Set[str]) -> Optional[str]:
            if dl_path in active_stack or dl_path not in self.display_lists:
                return inherited_tlut
            active_stack.add(dl_path)
            endian, data = self.display_lists[dl_path]
            end_ch = "<" if endian == 0 else ">"
            pos = OTR_HEADER_SIZE + 8
            last_timg: Optional[str] = None
            last_tlut: Optional[str] = inherited_tlut

            while pos + 8 <= len(data):
                w0, w1 = struct.unpack_from(f"{end_ch}II", data, pos)
                pos += 8
                op = (w0 >> 24) & 0xFF
                if op in expanded_ops:
                    if pos + 8 > len(data):
                        break
                    nw0, nw1 = struct.unpack_from(f"{end_ch}II", data, pos)
                    pos += 8
                    target = self.hash_to_path.get((nw0 << 32) | nw1)
                    if op == 0x20 and target:
                        last_timg = target
                        if target in self.textures:
                            self.dl_to_textures[dl_path].add(target)
                    elif op == 0x31 and target:
                        branch = (w0 >> 16) & 0xFF
                        ret_tlut = walk_dl(target, last_tlut, active_stack)
                        if branch != 0:  # G_DL_NOPUSH tails out
                            break
                        if ret_tlut:
                            last_tlut = ret_tlut
                elif op == 0xF0:  # G_LOADTLUT
                    if last_timg:
                        last_tlut = last_timg
                elif op in (0xF3, 0xF4):  # G_LOADBLOCK / G_LOADTILE
                    if last_timg and last_timg in ci_paths and last_tlut and last_tlut in self.textures:
                        pair_votes[last_timg][last_tlut] += 1
                elif op == 0xDF:
                    break

            active_stack.remove(dl_path)
            return last_tlut

        root_dls = sorted(set(self.display_lists.keys()) - called_dls)
        for dl in root_dls:
            walk_dl(dl, None, set())
        # Ensure cycles / uncalled sub-DLs are also walked
        for dl in sorted(self.display_lists.keys()):
            if dl not in self.dl_to_textures:
                walk_dl(dl, None, set())

        # Group TLUTs per directory for clean fallback (vr_*_pal_static, sceneTLUT, object TLUT)
        tluts_by_dir: Dict[str, List[str]] = collections.defaultdict(list)
        all_tlut_candidates: Set[str] = set()
        for counts in pair_votes.values():
            all_tlut_candidates.update(counts.keys())
        for p, t in self.textures.items():
            lower_p = p.lower()
            if "tlut" in lower_p or "pal" in lower_p or (
                t.tex_type == TextureType.RGBA16 and ((t.width == 16 and t.height == 16) or (t.width == 4 and t.height == 4))
            ):
                all_tlut_candidates.add(p)

        for tlut_p in sorted(all_tlut_candidates):
            dir_name = tlut_p.rsplit("/", 1)[0]
            tluts_by_dir[dir_name].append(tlut_p)

        for ci_p in sorted(ci_paths):
            votes = pair_votes.get(ci_p)
            if votes:
                self.ci_to_tluts[ci_p] = [p for p, _cnt in votes.most_common()]
                continue

            # Heuristic fallback 1: textures/vr_XYZ_static/<Name> -> textures/vr_XYZ_pal_static/
            dir_name, base_name = ci_p.rsplit("/", 1)
            if "_static" in dir_name and "_pal_static" not in dir_name:
                pal_dir = dir_name.replace("_static", "_pal_static")
                cands = tluts_by_dir.get(pal_dir, [])
                if cands:
                    # Match numeric suffix (2BgTex -> Bg2TLUT) or default non-numbered TLUT
                    best = _pick_closest_tlut(base_name, cands, self.textures[ci_p].tex_type, self.textures)
                    if best:
                        self.ci_to_tluts[ci_p] = [best]
                        continue

            # Heuristic fallback 2: same directory *TLUT* matching bit depth
            cands = tluts_by_dir.get(dir_name, [])
            best = _pick_closest_tlut(base_name, cands, self.textures[ci_p].tex_type, self.textures)
            if best:
                self.ci_to_tluts[ci_p] = [best]

    def collect_scenes6_resources(self) -> Set[str]:
        """Collect all texture & OBGI paths belonging to the 6 reference scenes + Ruelle + shared 3D actors."""
        selected: Set[str] = set()
        target_dirs: Set[str] = set()

        # Walk MORO scene -> rooms -> objects / dlists / bg_images
        visited_moro: Set[str] = set()
        queue: collections.deque[str] = collections.deque()

        for p in sorted(self.moros.keys()):
            if any(f"/{sc}/" in p for sc in SCENES6_ROOT_SCENES):
                queue.append(p)
                target_dirs.add(p.rsplit("/", 1)[0])

        object_names: Set[str] = set(SCENES6_ALWAYS_OBJECTS)
        while queue:
            mp = queue.popleft()
            if mp in visited_moro or mp not in self.moros:
                continue
            visited_moro.add(mp)
            endian, data = self.moros[mp]
            refs = parse_moro_refs(data, endian)
            for room_p in refs.rooms:
                if room_p not in visited_moro:
                    queue.append(room_p)
                if "/" in room_p:
                    target_dirs.add(room_p.rsplit("/", 1)[0])
            for ah in refs.alt_headers:
                if ah not in visited_moro:
                    queue.append(ah)
            for oid in refs.object_ids:
                seg = OBJECT_TABLE.get(oid)
                if seg:
                    object_names.add(seg)
            if refs.special_object_id > 0:
                seg = OBJECT_TABLE.get(refs.special_object_id)
                if seg:
                    object_names.add(seg)
            for bg_p in refs.bg_image_paths:
                if bg_p in self.textures or bg_p in self.backgrounds:
                    selected.add(bg_p)

        for obj in object_names:
            target_dirs.add(f"objects/{obj}")
        for vr in SCENES6_ALWAYS_VR_DIRS:
            target_dirs.add(f"textures/{vr}")

        for path in self.entries:
            if path in self.backgrounds:
                if any(f"/{sc}/" in path for sc in SCENES6_ROOT_SCENES):
                    selected.add(path)
                continue
            if path in self.textures or path in self.raw_image_mods:
                dir_name = path.rsplit("/", 1)[0]
                if dir_name in target_dirs:
                    selected.add(path)

        return selected

    def prune_for_items(self, keep_paths: Set[str]) -> None:
        """Release Display List, Scene MORO, and unselected resource buffers to keep RAM low."""
        self.display_lists.clear()
        self.moros.clear()
        self.dl_to_textures.clear()
        self.hash_to_path.clear()
        self.textures = {k: v for k, v in self.textures.items() if k in keep_paths}
        self.backgrounds = {k: v for k, v in self.backgrounds.items() if k in keep_paths}
        self.raw_image_mods = {k: v for k, v in self.raw_image_mods.items() if k in keep_paths}


def _pick_closest_tlut(
    tex_base: str,
    candidates: List[str],
    ci_type: TextureType,
    textures: Dict[str, OtexHeader],
) -> Optional[str]:
    if not candidates:
        return None
    want_pixels = 16 if ci_type == TextureType.CI4 else 256
    # Prefer matching size & shared digit token (e.g. "2", "3", "4")
    digits_in_name = "".join(ch for ch in tex_base if ch.isdigit())

    def score(c_path: str) -> Tuple[int, int, str]:
        c_tex = textures.get(c_path)
        px = (c_tex.width * c_tex.height) if c_tex else 0
        size_match = 0 if px == want_pixels else (1 if px >= want_pixels else 2)
        c_base = c_path.rsplit("/", 1)[-1]
        c_digits = "".join(ch for ch in c_base if ch.isdigit())
        digit_match = 0 if (digits_in_name and digits_in_name == c_digits) or (not digits_in_name and not c_digits) else 1
        return (size_match, digit_match, c_path)

    return min(candidates, key=score)
