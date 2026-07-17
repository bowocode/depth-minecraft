#include "minecraft_export.hpp"
#include "voxelize.hpp"
#include "nbt.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

namespace da {

namespace {
using nbt::Tag;

// Serialize the palette list payload (element type COMPOUND + 4-byte length +
// one {Name} compound per block) into `out`. air is index 0; the rest follow
// voxelize_block_name() 1..48.
void serialize_palette(std::vector<uint8_t>& out) {
    out.push_back((uint8_t)Tag::COMPOUND);       // list element type
    size_t len_pos = out.size();                  // length placeholder offset
    for (int i = 0; i < 4; ++i) out.push_back(0);
    uint32_t count = 0;
    auto emit = [&](const char* name) {
        out.push_back((uint8_t)Tag::STRING); nbt::put_string(out, "Name");
        nbt::put_string(out, name);
        out.push_back((uint8_t)Tag::END);
        count++;
    };
    emit("minecraft:air");                         // index 0
    for (int i = 1; i < VOXEL_PALETTE_SIZE; ++i)
        emit(voxelize_block_name(i));
    out[len_pos + 0] = (uint8_t)(count >> 24);
    out[len_pos + 1] = (uint8_t)((count >> 16) & 0xFF);
    out[len_pos + 2] = (uint8_t)((count >> 8) & 0xFF);
    out[len_pos + 3] = (uint8_t)(count & 0xFF);
}

} // namespace

bool write_minecraft(const std::string& path,
                     const std::vector<float>& depth,
                     const std::vector<float>& conf,
                     const std::vector<std::array<float, 9>>& K,
                     const std::vector<std::array<float, 16>>& ext,
                     const std::vector<const uint8_t*>& images_u8,
                     int H, int W, int N, const MinecraftOptions& opt) {
    VoxelizeOptions vopt;
    vopt.size = opt.size;
    vopt.conf_thresh = opt.conf_thresh;
    vopt.conf_thresh_percentile = opt.conf_thresh_percentile;
    vopt.ensure_thresh_percentile = opt.ensure_thresh_percentile;
    vopt.base_fill = opt.base_fill;
    vopt.max_axis = 64;   // .nbt structures load via a Structure Block up to 48x48x48;
                         // cap at 64 so larger scenes split rather than overflow.
    VoxelGrid g = voxelize(depth, conf, K, ext, images_u8, H, W, N, vopt);
    if (g.nx == 0) return false;
    const int nx = g.nx, ny = g.ny, nz = g.nz;

    // Collect occupied voxels (air is implied by absence), with optional
    // base-fill already baked into the grid by voxelize().
    struct Voxel { int x, y, z, state; };
    std::vector<Voxel> blocks;
    blocks.reserve((size_t)nx * nz);
    int cap = opt.max_blocks > 0 ? opt.max_blocks : INT32_MAX;
    for (int x = 0; x < nx; ++x)
        for (int z = 0; z < nz; ++z)
            for (int y = 0; y < ny; ++y) {
                uint8_t s = g.grid[(size_t)x * ny * nz + (size_t)y * nz + z];
                if (s == 0) continue;
                blocks.push_back({x, y, z, (int)s});
                if ((int)blocks.size() >= cap) goto done;
            }
    done:;
    if (blocks.empty()) return false;
    std::sort(blocks.begin(), blocks.end(), [](const Voxel& a, const Voxel& b){
        if (a.z != b.z) return a.z < b.z;
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });

    // Serialize the full NBT root:
    //   Compound("") { DataVersion:Int, size:Int[3], palette:List, blocks:List }
    std::vector<uint8_t> n;
    nbt::put_u8(n, Tag::COMPOUND); nbt::put_string(n, "");            // root
    nbt::put_name(n, Tag::INT, "DataVersion"); nbt::put_i32(n, opt.data_version);
    nbt::put_name(n, Tag::INT_ARRAY, "size");
    nbt::put_i32(n, 3); nbt::put_i32(n, nx); nbt::put_i32(n, ny); nbt::put_i32(n, nz);
    nbt::put_name(n, Tag::LIST, "palette"); serialize_palette(n);
    nbt::put_name(n, Tag::LIST, "blocks");
    nbt::put_u8(n, Tag::COMPOUND);                                  // element type
    {
        uint32_t cnt = (uint32_t)blocks.size();
        nbt::put_i32(n, (int32_t)cnt);
    }
    for (const Voxel& v : blocks) {
        nbt::put_name(n, Tag::INT_ARRAY, "pos");
        nbt::put_i32(n, 3); nbt::put_i32(n, v.x); nbt::put_i32(n, v.y); nbt::put_i32(n, v.z);
        nbt::put_name(n, Tag::INT, "state"); nbt::put_i32(n, v.state);
        nbt::put_u8(n, Tag::END);
    }
    nbt::put_u8(n, Tag::END);                                       // end root

    std::vector<uint8_t> gz;
    nbt::gzip(n, gz);
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write((const char*)gz.data(), (std::streamsize)gz.size());
    return f.good();
}

} // namespace da
