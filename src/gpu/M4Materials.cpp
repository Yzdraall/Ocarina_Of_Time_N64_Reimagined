#include "gpu/M4Materials.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace oot::gpu {

namespace {

namespace fs = std::filesystem;

std::once_flag g_once;
bool g_loaded = false;
std::string g_root;
std::unordered_map<std::string, MaterialEntry> g_entries;
std::unordered_map<std::string, std::string> g_lowerIndex; // lower-case key -> key
MaterialStats g_stats;

std::string Lower(std::string s) {
    for (char& c : s) {
        c = (char)std::tolower((unsigned char)c);
    }
    return s;
}

// --- Minimal JSON reader (objects, arrays, strings, numbers, literals) for the manifest schema. ---
struct Json {
    const char* p;
    const char* end;
    bool ok = true;

    void Ws() {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
            ++p;
        }
    }
    bool Eat(char c) {
        Ws();
        if (p < end && *p == c) {
            ++p;
            return true;
        }
        return false;
    }
    bool String(std::string& out) {
        Ws();
        if (p >= end || *p != '"') {
            return ok = false;
        }
        ++p;
        out.clear();
        while (p < end && *p != '"') {
            char c = *p++;
            if (c == '\\' && p < end) {
                char e = *p++;
                switch (e) {
                    case 'n': c = '\n'; break;
                    case 't': c = '\t'; break;
                    case 'r': c = '\r'; break;
                    case 'b': c = '\b'; break;
                    case 'f': c = '\f'; break;
                    case 'u': {
                        // Paths are ASCII; keep the code unit when it fits.
                        unsigned v = 0;
                        for (int i = 0; i < 4 && p < end; ++i, ++p) {
                            v = v * 16 + (unsigned)(std::isdigit((unsigned char)*p) ? *p - '0'
                                                                                     : (std::tolower(*p) - 'a' + 10));
                        }
                        c = v < 128 ? (char)v : '?';
                        break;
                    }
                    default: c = e; break;
                }
            }
            out.push_back(c);
        }
        if (p >= end) {
            return ok = false;
        }
        ++p;
        return true;
    }
    void Skip() {
        Ws();
        if (p >= end) {
            ok = false;
            return;
        }
        if (*p == '"') {
            std::string tmp;
            String(tmp);
        } else if (*p == '{' || *p == '[') {
            const char close = *p == '{' ? '}' : ']';
            const bool obj = *p == '{';
            ++p;
            if (Eat(close)) {
                return;
            }
            do {
                if (obj) {
                    std::string k;
                    if (!String(k) || !Eat(':')) {
                        ok = false;
                        return;
                    }
                }
                Skip();
            } while (ok && Eat(','));
            if (!Eat(close)) {
                ok = false;
            }
        } else {
            while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r') {
                ++p;
            }
        }
    }
};

bool ParseManifest(const std::string& text, const fs::path& root) {
    Json j{ text.data(), text.data() + text.size() };
    if (!j.Eat('{')) {
        return false;
    }
    if (j.Eat('}')) {
        return true;
    }
    do {
        std::string key;
        if (!j.String(key) || !j.Eat(':')) {
            return false;
        }
        if (key != "entries") {
            j.Skip();
            continue;
        }
        if (!j.Eat('{')) {
            return false;
        }
        if (j.Eat('}')) {
            continue;
        }
        do {
            std::string res;
            if (!j.String(res) || !j.Eat(':') || !j.Eat('{')) {
                return false;
            }
            MaterialEntry e;
            if (!j.Eat('}')) {
                do {
                    std::string field, value;
                    if (!j.String(field) || !j.Eat(':')) {
                        return false;
                    }
                    j.Ws();
                    if (j.p < j.end && *j.p == '"') {
                        j.String(value);
                    } else {
                        j.Skip();
                        continue;
                    }
                    auto resolve = [&](const std::string& rel) {
                        fs::path fp = fs::path(rel);
                        if (fp.is_relative()) {
                            fp = root / fp;
                        }
                        return fp.lexically_normal().string();
                    };
                    if (field == "category") {
                        e.category = value;
                    } else if (field == "albedo") {
                        e.albedo = resolve(value);
                    } else if (field == "normal") {
                        e.normal = resolve(value);
                    } else if (field == "roughness" || field == "orm") {
                        e.orm = resolve(value);
                    } else if (field == "emissive") {
                        e.emissive = resolve(value);
                    }
                } while (j.ok && j.Eat(','));
                if (!j.Eat('}')) {
                    return false;
                }
            }
            const std::string norm = NormalizeResourcePath(res);
            g_lowerIndex[Lower(norm)] = norm;
            g_entries[norm] = std::move(e);
        } while (j.ok && j.Eat(','));
        if (!j.Eat('}')) {
            return false;
        }
    } while (j.ok && j.Eat(','));
    return j.ok;
}

fs::path FindRoot() {
    if (const char* env = std::getenv("OOT_HD_OVERRIDES")) {
        if (*env != '\0' && fs::exists(fs::path(env) / "manifest.json")) {
            return fs::path(env);
        }
    }
    std::error_code ec;
    fs::path cur = fs::current_path(ec);
    for (int depth = 0; depth < 4 && !cur.empty(); ++depth) {
        for (const char* rel : { "hd_overrides", "runtime_assets/hd_overrides" }) {
            const fs::path cand = cur / rel;
            if (fs::exists(cand / "manifest.json", ec)) {
                return cand;
            }
        }
        if (!cur.has_parent_path() || cur.parent_path() == cur) {
            break;
        }
        cur = cur.parent_path();
    }
    return {};
}

uint32_t BlockBytes(uint32_t fmt) {
    switch (fmt) {
        case 70: case 71: case 72:   // BC1
        case 79: case 80: case 81:   // BC4
            return 8;
        case 76: case 77: case 78:   // BC3
        case 82: case 83: case 84:   // BC5
        case 97: case 98: case 99:   // BC7
            return 16;
        default:
            return 0;
    }
}

uint32_t BytesPerPixel(uint32_t fmt) {
    switch (fmt) {
        case 27: case 28: case 29: case 87: case 88: case 90: case 91:
            return 4;
        default:
            return 0;
    }
}

} // namespace

std::string NormalizeResourcePath(const std::string& path) {
    std::string s = path;
    std::replace(s.begin(), s.end(), '\\', '/');
    static const char kPrefix[] = "__OTR__";
    if (s.rfind(kPrefix, 0) == 0) {
        s.erase(0, sizeof(kPrefix) - 1);
    }
    size_t i = 0;
    while (i < s.size() && s[i] == '/') {
        ++i;
    }
    return s.substr(i);
}

bool EnsureMaterialManifest() noexcept {
    std::call_once(g_once, [] {
        try {
            const fs::path root = FindRoot();
            if (root.empty()) {
                return;
            }
            std::ifstream f(root / "manifest.json", std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (ParseManifest(text, root)) {
                g_root = root.string();
                g_loaded = true;
                g_stats.manifestEntries = (uint32_t)g_entries.size();
            } else {
                g_entries.clear();
                g_lowerIndex.clear();
            }
        } catch (...) {
            g_entries.clear();
            g_lowerIndex.clear();
        }
    });
    return g_loaded;
}

size_t MaterialCount() noexcept {
    return g_entries.size();
}

const std::string& MaterialRoot() noexcept {
    return g_root;
}

const MaterialEntry* FindMaterial(const std::string& resourcePath) noexcept {
    if (!g_loaded || resourcePath.empty()) {
        return nullptr;
    }
    try {
        const std::string norm = NormalizeResourcePath(resourcePath);
        auto it = g_entries.find(norm);
        if (it != g_entries.end()) {
            return &it->second;
        }
        auto li = g_lowerIndex.find(Lower(norm));
        if (li != g_lowerIndex.end()) {
            return &g_entries[li->second];
        }
    } catch (...) {
    }
    return nullptr;
}

bool ParseDds(const uint8_t* b, size_t size, DdsImage& out, std::string* error) noexcept {
    auto fail = [&](const char* why) {
        if (error) {
            *error = why;
        }
        return false;
    };
    if (size < 128 || std::memcmp(b, "DDS ", 4) != 0) {
        return fail("not a DDS file");
    }
    auto u32 = [&](size_t off) {
        uint32_t v;
        std::memcpy(&v, b + off, 4);
        return v;
    };
    const uint32_t height = u32(12), width = u32(16);
    uint32_t mips = std::max<uint32_t>(1u, u32(28));
    const uint32_t pfFlags = u32(80);
    const uint32_t fourCC = u32(84);
    size_t dataOff = 128;
    uint32_t fmt = 0;
    if ((pfFlags & 0x4u) != 0 && fourCC == 0x30315844u) { // "DX10"
        if (size < 148) {
            return fail("truncated DX10 header");
        }
        fmt = u32(128);
        dataOff = 148;
    } else if ((pfFlags & 0x4u) != 0) {
        if (fourCC == 0x31545844u) {
            fmt = 71; // DXT1 -> BC1_UNORM
        } else if (fourCC == 0x35545844u) {
            fmt = 77; // DXT5 -> BC3_UNORM
        } else {
            return fail("unsupported FourCC");
        }
    } else if (u32(88) == 32 && u32(92) == 0xFFu && u32(96) == 0xFF00u && u32(100) == 0xFF0000u) {
        fmt = 28; // RGBA8 legacy
    } else {
        return fail("unsupported pixel format");
    }
    const uint32_t blk = BlockBytes(fmt), bpp = BytesPerPixel(fmt);
    if (blk == 0 && bpp == 0) {
        return fail("unsupported DXGI format");
    }
    if (width == 0 || height == 0 || width > 16384 || height > 16384) {
        return fail("bad dimensions");
    }
    out = DdsImage{};
    out.width = width;
    out.height = height;
    out.dxgiFormat = fmt;
    size_t off = 0;
    uint32_t w = width, h = height;
    for (uint32_t m = 0; m < mips; ++m) {
        uint32_t rowPitch, rows;
        if (blk) {
            rowPitch = std::max(1u, (w + 3) / 4) * blk;
            rows = std::max(1u, (h + 3) / 4);
        } else {
            rowPitch = w * bpp;
            rows = h;
        }
        const size_t slice = (size_t)rowPitch * rows;
        if (dataOff + off + slice > size) {
            if (m == 0) {
                return fail("truncated pixel data");
            }
            mips = m; // keep the complete levels
            break;
        }
        out.levels.push_back({ off, rowPitch, (uint32_t)slice });
        off += slice;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    out.mipCount = (uint32_t)out.levels.size();
    out.data.assign(b + dataOff, b + dataOff + off);
    return true;
}

bool LoadDds(const std::string& path, DdsImage& out, std::string* error) noexcept {
    try {
        std::ifstream f(fs::path(path), std::ios::binary);
        if (!f) {
            if (error) {
                *error = "cannot open " + path;
            }
            return false;
        }
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        return ParseDds(bytes.data(), bytes.size(), out, error);
    } catch (...) {
        return false;
    }
}

uint32_t DdsLinearViewFormat(uint32_t f) noexcept {
    switch (f) {
        case 29: return 28; // R8G8B8A8_UNORM_SRGB -> UNORM
        case 72: return 71; // BC1
        case 78: return 77; // BC3
        case 99: return 98; // BC7
        case 91: return 87; // B8G8R8A8
        default: return f;
    }
}

MaterialStats& GetMaterialStats() noexcept {
    return g_stats;
}

} // namespace oot::gpu
