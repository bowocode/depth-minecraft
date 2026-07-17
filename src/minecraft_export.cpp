#include "minecraft_export.hpp"

#include "reconstruct.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

namespace da {

namespace {

// ---------------------------------------------------------------------------
// Curated vanilla Minecraft block palette. Each entry is the RGB color the
// block appears as (for nearest-color matching) plus its block id. All blocks
// are vanilla Minecraft Java (no mods), so the resulting .nbt loads cleanly
// with a Structure Block. We use the 16 dye-color families of wool + concrete
// (flat, vivid, well-separated) plus a handful of neutrals (stone, dirt, grass,
// sand, water, wood) for natural fills. Palette index 0 is "air" so empty
// voxels need no block entry.
// ---------------------------------------------------------------------------
struct BlockEntry {
    uint8_t r, g, b;
    const char* id;
};
const BlockEntry kBlocks[] = {
    // index 1..16 : wool (16 colors)
    { 0xE9, 0xEC, 0xF0, "minecraft:white_wool" },
    { 0xF9, 0x32, 0x32, "minecraft:orange_wool" },
    { 0x9C, 0x5C, 0xCD, "minecraft:magenta_wool" },
    { 0x4B, 0x7B, 0xEC, "minecraft:light_blue_wool" },
    { 0xF8, 0xC7, 0x27, "minecraft:yellow_wool" },
    { 0x41, 0xCC, 0x3A, "minecraft:lime_wool" },
    { 0xD2, 0x6C, 0xC1, "minecraft:pink_wool" },
    { 0x8A, 0x8A, 0x8A, "minecraft:gray_wool" },
    { 0x3F, 0x3F, 0x3F, "minecraft:light_gray_wool" },
    { 0x22, 0x6B, 0x8C, "minecraft:cyan_wool" },
    { 0x80, 0x37, 0x50, "minecraft:purple_wool" },
    { 0x35, 0x39, 0x83, "minecraft:blue_wool" },
    { 0x76, 0x54, 0x28, "minecraft:brown_wool" },
    { 0x36, 0x69, 0x2E, "minecraft:green_wool" },
    { 0x9D, 0x37, 0x3E, "minecraft:red_wool" },
    { 0x18, 0x16, 0x16, "minecraft:black_wool" },
    // index 17..32 : concrete (slightly darker, more saturated)
    { 0xA0, 0xA7, 0xA7, "minecraft:white_concrete" },
    { 0xE8, 0x71, 0x2C, "minecraft:orange_concrete" },
    { 0xBD, 0x44, 0xDA, "minecraft:magenta_concrete" },
    { 0x3A, 0xAF, 0xE9, "minecraft:light_blue_concrete" },
    { 0xED, 0xCD, 0x26, "minecraft:yellow_concrete" },
    { 0x5E, 0x9C, 0x35, "minecraft:lime_concrete" },
    { 0xF4, 0x9C, 0xBF, "minecraft:pink_concrete" },
    { 0x47, 0x4F, 0x52, "minecraft:gray_concrete" },
    { 0x9D, 0x9D, 0x97, "minecraft:light_gray_concrete" },
    { 0x16, 0x93, 0x9C, "minecraft:cyan_concrete" },
    { 0x6B, 0x29, 0x82, "minecraft:purple_concrete" },
    { 0x23, 0x4B, 0x97, "minecraft:blue_concrete" },
    { 0x6C, 0x3D, 0x13, "minecraft:brown_concrete" },
    { 0x4A, 0x67, 0x26, "minecraft:green_concrete" },
    { 0x8E, 0x21, 0x21, "minecraft:red_concrete" },
    { 0x1D, 0x1C, 0x21, "minecraft:black_concrete" },
    // index 33.. : neutrals / naturals for base_fill and detail
    { 0x7E, 0x7E, 0x7E, "minecraft:stone" },
    { 0x86, 0x6D, 0x53, "minecraft:dirt" },
    { 0x6A, 0x6A, 0x2C, "minecraft:grass_block" },
    { 0xDB, 0xD7, 0xA0, "minecraft:sand" },
    { 0x37, 0x4F, 0xD0, "minecraft:water" },
    { 0x6E, 0x56, 0x3A, "minecraft:oak_planks" },
    { 0x4A, 0x38, 0x22, "minecraft:oak_log" },
    { 0xB8, 0xB8, 0xB8, "minecraft:smooth_stone" },
    { 0x6C, 0x6C, 0x6C, "minecraft:cobblestone" },
    { 0x8B, 0x8B, 0x8B, "minecraft:stone_bricks" },
    { 0xA2, 0x9A, 0x85, "minecraft:terracotta" },
    { 0xC8, 0xC8, 0xC8, "minecraft:quartz_block" },
    { 0x9C, 0x76, 0x4C, "minecraft:clay" },
    { 0x53, 0x53, 0x53, "minecraft:deepslate" },
    { 0x6F, 0x6F, 0x6F, "minecraft:tuff" },
    { 0x5B, 0x5B, 0x5B, "minecraft:bedrock" },
};
const int kNumColorBlocks = 32;   // wool 1..16 + concrete 17..32 : color-matched
const int kStoneIdx = 32;         // kBlocks[] index of "minecraft:stone" used for base_fill

// ---------------------------------------------------------------------------
// NBT writer (big-endian, as in the on-disk format). We build the whole
// structure tag tree into a byte buffer then gzip it. No external NBT/zlib
// dependency — gzip uses RFC 1952 stored (uncompressed) deflate blocks plus a
// hand-rolled CRC32, which is a valid gzip stream any decoder accepts.
// ---------------------------------------------------------------------------
struct Nbt {
    std::vector<uint8_t> b;
    void u8(uint8_t v) { b.push_back(v); }
    void u16(uint16_t v) { b.push_back(v >> 8); b.push_back(v & 0xFF); }
    void i32(int32_t v) { uint32_t u = (uint32_t)v; b.push_back(u >> 24); b.push_back((u >> 16) & 0xFF); b.push_back((u >> 8) & 0xFF); b.push_back(u & 0xFF); }
    void str(const char* s) {
        size_t n = std::strlen(s);
        u16((uint16_t)n);
        for (size_t i = 0; i < n; ++i) b.push_back((uint8_t)s[i]);
    }
    // Tag type IDs
    enum { END = 0, BYTE = 1, SHORT = 2, INT = 3, LONG = 4, FLOAT = 5, DOUBLE = 6,
           BYTE_ARRAY = 7, STRING = 8, LIST = 9, COMPOUND = 10, INT_ARRAY = 11, LONG_ARRAY = 12 };
};

// CRC32 (IEEE polynomial, standard gzip table).
uint32_t crc32(const uint8_t* p, size_t n) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i)
        crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

// Write a gzip stream wrapping `payload` with one stored deflate block per
// 65535-byte chunk (BFINAL set on the last). Valid per RFC 1952.
bool gzip_stored(const std::vector<uint8_t>& payload, std::vector<uint8_t>& out) {
    out.insert(out.end(), {0x1F, 0x8B, 0x08, 0x00, 0,0,0,0, 0x00, 0xFF}); // hdr
    size_t off = 0;
    while (off < payload.size()) {
        size_t chunk = payload.size() - off;
        if (chunk > 65535) chunk = 65535;
        uint8_t bfinal = (off + chunk >= payload.size()) ? 1 : 0;
        out.push_back(bfinal);                 // BFINAL | BTYPE=00 (stored)
        out.push_back((uint8_t)(chunk & 0xFF)); out.push_back((uint8_t)((chunk >> 8) & 0xFF)); // LEN
        uint16_t nlen = (uint16_t)(~chunk);
        out.push_back((uint8_t)(nlen & 0xFF)); out.push_back((uint8_t)((nlen >> 8) & 0xFF));    // NLEN
        out.insert(out.end(), payload.begin() + off, payload.begin() + off + chunk);
        off += chunk;
    }
    uint32_t crc = crc32(payload.data(), payload.size());
    for (int i = 0; i < 4; ++i) out.push_back((uint8_t)((crc >> (8 * i)) & 0xFF)); // CRC32 LE
    uint32_t isize = (uint32_t)payload.size();
    for (int i = 0; i < 4; ++i) out.push_back((uint8_t)((isize >> (8 * i)) & 0xFF)); // ISIZE LE
    return true;
}

// 3x4 extrinsic -> 4x4 (append [0,0,0,1]).
std::array<float,16> to4x4(const std::array<float,12>& ext) {
    std::array<float,16> e{};
    for (int i = 0; i < 12; ++i) e[i] = ext[i];
    e[12]=0; e[13]=0; e[14]=0; e[15]=1;
    return e;
}

} // namespace

bool write_minecraft(const std::string& path,
                     const std::vector<float>& depth,
                     const std::vector<float>& conf,
                     const std::vector<std::array<float, 9>>& K,
                     const std::vector<std::array<float, 16>>& ext,
                     const std::vector<const uint8_t*>& images_u8,
                     int H, int W, int N, const MinecraftOptions& opt) {
    // 1) Adaptive confidence threshold (mirrors write_glb).
    float conf_thr;
    if (conf.empty()) {
        conf_thr = opt.conf_thresh;
    } else {
        double lower = percentile_linear(conf, opt.conf_thresh_percentile);
        double upper = percentile_linear(conf, opt.ensure_thresh_percentile);
        conf_thr = (float)std::min(std::max((double)opt.conf_thresh, lower), upper);
    }

    // 2) Back-project depth into a world point cloud + colors (single frame).
    WorldPoints wp = back_project(depth, conf, K, ext, images_u8, H, W, N, conf_thr);
    const size_t npts = wp.xyz.size() / 3;
    if (npts == 0) return false;

    // 3) glTF-style alignment to the first camera (so +X = right, +Y = up,
    //    +Z = toward viewer), then center on the per-axis median. This mirrors
    //    write_glb exactly; we reuse the aligned frame for voxelization.
    double A_no_center[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    if (N > 0) {
        const auto& w = ext[0];
        for (int c = 0; c < 4; ++c) {
            A_no_center[0*4+c] = (double)w[0*4+c];
            A_no_center[1*4+c] = -(double)w[1*4+c];
            A_no_center[2*4+c] = -(double)w[2*4+c];
            A_no_center[3*4+c] = (double)w[3*4+c];
        }
    }
    auto apply = [&](double x, double y, double z, double& ox, double& oy, double& oz) {
        ox = A_no_center[0]*x + A_no_center[1]*y + A_no_center[2]*z + A_no_center[3];
        oy = A_no_center[4]*x + A_no_center[5]*y + A_no_center[6]*z + A_no_center[7];
        oz = A_no_center[8]*x + A_no_center[9]*y + A_no_center[10]*z + A_no_center[11];
    };
    std::vector<float> px, py, pz;
    px.reserve(npts); py.reserve(npts); pz.reserve(npts);
    for (size_t p = 0; p < npts; ++p) {
        double ox, oy, oz;
        apply(wp.xyz[3*p], wp.xyz[3*p+1], wp.xyz[3*p+2], ox, oy, oz);
        px.push_back((float)ox); py.push_back((float)oy); pz.push_back((float)oz);
    }
    double center[3] = {0,0,0};
    center[0] = percentile_linear(px, 50.0);
    center[1] = percentile_linear(py, 50.0);
    center[2] = percentile_linear(pz, 50.0);

    // 4) Per-axis extents of the centered cloud, then scale to the target
    //    voxel count along the LONGEST axis. The other axes keep their
    //    aspect ratio. We treat aligned +X as Minecraft X (image width),
    //    aligned +Y as Minecraft Y (depth => height of the relief), and
    //    aligned +Z as Minecraft Z (image height). This produces a standing
    //    relief sculpture: the photo's left-right maps to X, top-bottom maps
    //    to Z, and depth maps to how far the surface rises (Y).
    std::vector<double> ax(px.size()), ay(py.size()), az(pz.size());
    for (size_t p = 0; p < npts; ++p) {
        ax[p] = (double)px[p] - center[0];
        ay[p] = (double)py[p] - center[1];
        az[p] = (double)pz[p] - center[2];
    }
    auto extent = [](const std::vector<double>& v) {
        double lo = v[0], hi = v[0];
        for (double x : v) { lo = std::min(lo, x); hi = std::max(hi, x); }
        return std::make_pair(lo, hi);
    };
    auto ex = extent(ax), ey = extent(ay), ez = extent(az);
    double wX = ex.second - ex.first, wY = ey.second - ey.first, wZ = ez.second - ez.first;
    if (wX < 1e-9 || wY < 1e-9 || wZ < 1e-9) return false;
    double longest = std::max(wX, std::max(wY, wZ));
    double voxel = longest / std::max(opt.size, 1);
    int nx = std::max(1, (int)std::ceil(wX / voxel));
    int ny = std::max(1, (int)std::ceil(wY / voxel));
    int nz = std::max(1, (int)std::ceil(wZ / voxel));
    // Cap each axis at 64 — beyond that the Structure Block can't load it
    // (use /place or split). Keeps memory bounded.
    auto clamp_axis = [](int n) { return n > 64 ? 64 : n; };
    nx = clamp_axis(nx); ny = clamp_axis(ny); nz = clamp_axis(nz);
    // Recompute voxel per axis from the clamped dims so quantization is exact.
    double vx = wX / nx, vy = wY / ny, vz = wZ / nz;

    auto quant = [](double val, double lo, double vsize, int n) {
        int q = (int)std::floor((val - lo) / vsize);
        if (q < 0) q = 0;
        if (q >= n) q = n - 1;
        return q;
    };

    // 5) Voxelize. Each point drops into one cell; we accumulate the source
    //    pixel RGB so a cell with several points averages their color. A
    //    cell is a surface voxel; we keep the HIGHEST Y per (X,Z) column as
    //    the visible top, plus its average color, then base_fill drops a
    //    stone column down from there.
    // grid[x*ny*nz + y*nz + z] -> index into kBlocks (0 = empty)
    std::vector<uint8_t> grid((size_t)nx * ny * nz, 0);
    // color accumulator: per cell sum of RGB and count.
    std::vector<int> sumR((size_t)nx*ny*nz, 0), sumG((size_t)nx*ny*nz, 0), sumB((size_t)nx*ny*nz, 0), cnt((size_t)nx*ny*nz, 0);

    for (size_t p = 0; p < npts; ++p) {
        int cx = quant(ax[p], ex.first, vx, nx);
        int cy = quant(ay[p], ey.first, vy, ny);
        int cz = quant(az[p], ez.first, vz, nz);
        size_t idx = (size_t)cx * ny * nz + (size_t)cy * nz + cz;
        uint8_t r = wp.rgb[3*p], g = wp.rgb[3*p+1], bl = wp.rgb[3*p+2];
        sumR[idx] += r; sumG[idx] += g; sumB[idx] += bl; cnt[idx] += 1;
        // provisional surface color (matched later once averaged)
        grid[idx] = 1; // "occupied" placeholder
    }

    // Match each occupied cell's average color to the nearest color block.
    for (size_t idx = 0; idx < grid.size(); ++idx) {
        if (cnt[idx] == 0) { grid[idx] = 0; continue; }
        int r = sumR[idx] / cnt[idx], g = sumG[idx] / cnt[idx], b = sumB[idx] / cnt[idx];
        int best = 0; int bestD = INT32_MAX;
        for (int i = 0; i < kNumColorBlocks; ++i) {
            int dr = r - kBlocks[i].r, dg = g - kBlocks[i].g, db = b - kBlocks[i].b;
            int d = dr*dr + dg*dg + db*db;
            if (d < bestD) { bestD = d; best = i; }
        }
        grid[idx] = (uint8_t)(best + 1); // palette stores air(0) + kBlocks 1-indexed
    }

    // 6) Build the palette (air + all block ids). The .nbt palette is a list of
    //    {Name} compounds; a block's "state" indexes into it. air at index 0.
    //    Appends the palette list *payload* (element type + 4-byte length +
    //    elements) to `out`; the length placeholder is patched in place at the
    //    offset it was written (NOT absolute index 0 — `out` is non-empty here).
    auto serialize_palette = [&](std::vector<uint8_t>& out) {
        out.push_back((uint8_t)Nbt::COMPOUND); // list element type
        size_t len_pos = out.size();           // length placeholder offset
        out.push_back(0); out.push_back(0); out.push_back(0); out.push_back(0);
        uint32_t count = 0;
        auto emit = [&](const char* name) {
            // each element is a COMPOUND { "Name": String }
            out.push_back(Nbt::STRING); out.push_back(0); out.push_back(4); // "Name"
            out.push_back('N'); out.push_back('a'); out.push_back('m'); out.push_back('e');
            uint16_t n = (uint16_t)std::strlen(name);
            out.push_back(n >> 8); out.push_back(n & 0xFF);
            for (size_t i = 0; i < n; ++i) out.push_back((uint8_t)name[i]);
            out.push_back(Nbt::END);
            count++;
        };
        emit("minecraft:air");           // index 0
        for (int i = 0; i < (int)(sizeof(kBlocks)/sizeof(kBlocks[0])); ++i)
            emit(kBlocks[i].id);
        // patch the length placeholder we wrote at len_pos (big-endian u32).
        out[len_pos + 0] = (uint8_t)(count >> 24);
        out[len_pos + 1] = (uint8_t)((count >> 16) & 0xFF);
        out[len_pos + 2] = (uint8_t)((count >> 8) & 0xFF);
        out[len_pos + 3] = (uint8_t)(count & 0xFF);
    };

    // 7) Build the blocks list. Only emit occupied cells (air is implied by
    //    absence). If base_fill, also emit stone below each column's lowest
    //    surface block down to y=0. Collect (x,y,z,state) tuples.
    struct Voxel { int x,y,z; int state; };
    std::vector<Voxel> blocks;
    blocks.reserve((size_t)nx * nz); // rough: ~one surface voxel per column
    int cap = opt.max_blocks > 0 ? opt.max_blocks : INT32_MAX;

    for (int cx = 0; cx < nx; ++cx) {
        for (int cz = 0; cz < nz; ++cz) {
            // find lowest and highest occupied y in this column
            int loY = -1, hiY = -1;
            for (int cy = 0; cy < ny; ++cy) {
                size_t idx = (size_t)cx*ny*nz + (size_t)cy*nz + cz;
                if (grid[idx] != 0) {
                    if (loY < 0) loY = cy;
                    hiY = cy;
                }
            }
            if (hiY < 0) continue; // empty column
            for (int cy = loY; cy <= hiY; ++cy) {
                size_t idx = (size_t)cx*ny*nz + (size_t)cy*nz + cz;
                if (grid[idx] == 0) continue;
                blocks.push_back({cx, cy, cz, (int)grid[idx]});
                if ((int)blocks.size() >= cap) goto done;
            }
            if (opt.base_fill) {
                for (int cy = 0; cy < loY; ++cy) {
                    blocks.push_back({cx, cy, cz, kStoneIdx + 1}); // stone palette index
                    if ((int)blocks.size() >= cap) goto done;
                }
            }
        }
    }
    done:;

    // 8) Sort blocks by z,y,x so the .nbt reads top-to-bottom-left-to-right
    //    (purely cosmetic; the loader doesn't care).
    std::sort(blocks.begin(), blocks.end(), [](const Voxel& a, const Voxel& b){
        if (a.z != b.z) return a.z < b.z;
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });

    // 9) Serialize the full NBT root:
    //    Compound("") { DataVersion:Int, size:Int[3], palette:List, blocks:List }
    std::vector<uint8_t> nbt;
    auto put = [&](uint8_t v){ nbt.push_back(v); };
    auto put_i32 = [&](int32_t v){ uint32_t u=(uint32_t)v; put(u>>24); put((u>>16)&0xFF); put((u>>8)&0xFF); put(u&0xFF); };
    auto put_str = [&](const char* s){ uint16_t n=(uint16_t)std::strlen(s); put(n>>8); put(n&0xFF); for(size_t i=0;i<n;++i) put((uint8_t)s[i]); };

    // root
    put(Nbt::COMPOUND); put_str(""); // root name ""
    // DataVersion : Int (id 3) named "DataVersion"
    put(Nbt::INT); put_str("DataVersion"); put_i32(opt.data_version);
    // size : IntArray (id 11) named "size"
    put(Nbt::INT_ARRAY); put_str("size");
    put_i32(3);                  // length 3
    put_i32(nx); put_i32(ny); put_i32(nz);

    // palette : List (id 9) named "palette"
    put(Nbt::LIST); put_str("palette");
    serialize_palette(nbt);

    // blocks : List (id 9) named "blocks", element type COMPOUND
    put(Nbt::LIST); put_str("blocks");
    put(Nbt::COMPOUND);          // element type
    {
        uint32_t n = (uint32_t)blocks.size();
        put(n>>24); put((n>>16)&0xFF); put((n>>8)&0xFF); put(n&0xFF);
    }
    for (const Voxel& v : blocks) {
        // element compound { "pos": Int[3], "state": Int }
        put(Nbt::INT_ARRAY); put_str("pos"); put_i32(3); put_i32(v.x); put_i32(v.y); put_i32(v.z);
        put(Nbt::INT); put_str("state"); put_i32(v.state);
        put(Nbt::END);
    }

    put(Nbt::END); // end root compound

    // 10) gzip-compress and write.
    std::vector<uint8_t> gz;
    if (!gzip_stored(nbt, gz)) return false;
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write((const char*)gz.data(), (std::streamsize)gz.size());
    return f.good();
}

} // namespace da
