#include "voxelize.hpp"

#include "reconstruct.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace da {

namespace {

struct BlockEntry {
    uint8_t r, g, b;
    const char* id;
};

// Curated vanilla Minecraft block palette. 16 wool + 16 concrete (vivid,
// well-separated, used for color matching) + 16 neutrals/naturals (used for
// detail and the stone base fill). All vanilla Minecraft Java (no mods).
// Index 0..15 wool, 16..31 concrete, 32..47 naturals. Palette index in the
// grid is (array index + 1); 0 is air.
const BlockEntry kBlocks[] = {
    // 16 wool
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
    // 16 concrete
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
    // 16 naturals / neutrals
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
const int kNumColorBlocks = 32;   // wool + concrete : the color-matched set
const int kStoneIdx = 32;         // kBlocks[] index of "minecraft:stone" (base fill)

} // namespace

const char* voxelize_block_name(int palette_index) {
    // palette_index 0 = air; 1..48 -> kBlocks[0..47].
    int i = palette_index - 1;
    if (i < 0 || i >= (int)(sizeof(kBlocks) / sizeof(kBlocks[0]))) return "minecraft:air";
    return kBlocks[i].id;
}

bool voxelize_block_rgb(int palette_index, uint8_t& r, uint8_t& g, uint8_t& b) {
    int i = palette_index - 1;
    if (i < 0 || i >= (int)(sizeof(kBlocks) / sizeof(kBlocks[0]))) return false;
    r = kBlocks[i].r; g = kBlocks[i].g; b = kBlocks[i].b;
    return true;
}

VoxelGrid voxelize(const std::vector<float>& depth,
                    const std::vector<float>& conf,
                    const std::vector<std::array<float, 9>>& K,
                    const std::vector<std::array<float, 16>>& ext,
                    const std::vector<const uint8_t*>& images_u8,
                    int H, int W, int N, const VoxelizeOptions& opt) {
    VoxelGrid g;

    // 1) Adaptive confidence threshold (mirrors write_glb), unless keep_all.
    float conf_thr;
    if (opt.keep_all) {
        conf_thr = 0.0f;                   // accept every pixel with valid depth
    } else if (conf.empty()) {
        conf_thr = opt.conf_thresh;
    } else {
        double lower = percentile_linear(conf, opt.conf_thresh_percentile);
        double upper = percentile_linear(conf, opt.ensure_thresh_percentile);
        conf_thr = (float)std::min(std::max((double)opt.conf_thresh, lower), upper);
    }

    // 2) Back-project depth into a world point cloud + colors (single frame).
    WorldPoints wp = back_project(depth, conf, K, ext, images_u8, H, W, N, conf_thr);
    const size_t npts = wp.xyz.size() / 3;
    if (npts == 0) return g;

    // 3) glTF-style alignment to the first camera, then center on the per-axis
    //    median. Mirrors write_glb; the aligned frame is what we voxelize.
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

    // 4) Per-axis extents of the centered cloud, scale to the target voxel
    //    count along the LONGEST axis; other axes keep aspect ratio.
    //    +X = image width, +Y = depth/relief, +Z = image height.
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
    if (wX < 1e-9 || wY < 1e-9 || wZ < 1e-9) return g;
    double longest = std::max(wX, std::max(wY, wZ));
    double voxel = longest / std::max(opt.size, 1);
    int nx = std::max(1, (int)std::ceil(wX / voxel));
    int ny = std::max(1, (int)std::ceil(wY / voxel));
    int nz = std::max(1, (int)std::ceil(wZ / voxel));
    int cap = std::max(opt.max_axis, 1);
    auto clamp_axis = [cap](int n) { return n > cap ? cap : n; };
    nx = clamp_axis(nx); ny = clamp_axis(ny); nz = clamp_axis(nz);
    double vx = wX / nx, vy = wY / ny, vz = wZ / nz;

    auto quant = [](double val, double lo, double vsize, int n) {
        int q = (int)std::floor((val - lo) / vsize);
        if (q < 0) q = 0;
        if (q >= n) q = n - 1;
        return q;
    };

    // 5) Voxelize: drop each point into a cell, accumulate source-pixel RGB so
    //    multi-point cells average their color.
    std::vector<uint8_t> grid((size_t)nx * ny * nz, 0);
    std::vector<int> sumR((size_t)nx*ny*nz, 0), sumG((size_t)nx*ny*nz, 0), sumB((size_t)nx*ny*nz, 0), cnt((size_t)nx*ny*nz, 0);

    for (size_t p = 0; p < npts; ++p) {
        int cx = quant(ax[p], ex.first, vx, nx);
        int cy = quant(ay[p], ey.first, vy, ny);
        int cz = quant(az[p], ez.first, vz, nz);
        size_t idx = (size_t)cx * ny * nz + (size_t)cy * nz + cz;
        sumR[idx] += wp.rgb[3*p]; sumG[idx] += wp.rgb[3*p+1]; sumB[idx] += wp.rgb[3*p+2]; cnt[idx] += 1;
        grid[idx] = 1;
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
        grid[idx] = (uint8_t)(best + 1); // air(0) + kBlocks 1-indexed
    }

    // 6) Base fill: stone below each column's lowest surface block down to y=0.
    if (opt.base_fill) {
        for (int cx = 0; cx < nx; ++cx) {
            for (int cz = 0; cz < nz; ++cz) {
                int loY = -1;
                for (int cy = 0; cy < ny; ++cy) {
                    size_t idx = (size_t)cx*ny*nz + (size_t)cy*nz + cz;
                    if (grid[idx] != 0) { loY = cy; break; }
                }
                if (loY < 0) continue;
                for (int cy = 0; cy < loY; ++cy) {
                    size_t idx = (size_t)cx*ny*nz + (size_t)cy*nz + cz;
                    grid[idx] = (uint8_t)(kStoneIdx + 1); // stone palette index
                }
            }
        }
    }

    g.nx = nx; g.ny = ny; g.nz = nz;
    g.grid = std::move(grid);
    return g;
}

VoxelGrid reorient_video_frame(const VoxelGrid& g) {
    // The voxelizer emits a relief where:
    //   x = image width, y = depth/relief thickness, z = image height.
    // For a walk-through gallery we want vertical billboards. The face that
    // matches the source is the min-Y plane; mapping to Minecraft:
    //   world X = image width (unchanged)
    //   world Y = image height (raw Z, bottom->top without flip)
    //   world Z = depth (raw Y, toward the walk path)
    // No vertical flip: image row 0 already maps to the top of the relief.
    VoxelGrid r;
    r.nx = g.nx;
    r.ny = g.nz;
    r.nz = g.ny;
    r.grid.assign((size_t)r.nx * r.ny * r.nz, 0);
    for (int x = 0; x < g.nx; ++x)
        for (int y = 0; y < g.ny; ++y)
            for (int z = 0; z < g.nz; ++z) {
                uint8_t v = g.grid[(size_t)x * g.ny * g.nz + (size_t)y * g.nz + z];
                if (v == 0) continue;
                size_t dst = (size_t)x * r.ny * r.nz + (size_t)z * r.nz + y;
                r.grid[dst] = v;
            }
    return r;
}

} // namespace da
