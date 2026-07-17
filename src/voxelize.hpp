#pragma once
// Shared voxelization used by both the .nbt structure exporter (minecraft_export)
// and the world-save exporter (world_export). Both take the same depth+pose
// back-projection, align it like write_glb, quantize to an integer block grid
// (X = image width, Z = image height, Y = depth/relief height), color-match each
// occupied cell to the nearest vanilla Minecraft block, and optionally base-fill
// each column down to y=0 with stone.
//
// Keeping this in one place means the two exporters always produce the same
// sculpture from the same input; only the on-disk container differs (.nbt vs a
// full Java Edition world save).
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace da {

// Vanilla Minecraft block palette used for color matching. Mirrors the
// kBlocks table in voxelize.cpp: 16 wool + 16 concrete + 16 naturals.
// `voxelize_block_name(idx)` returns the block id string for a palette
// index (1..48); index 0 is air.
struct VoxelGrid {
    int nx = 0, ny = 0, nz = 0;          // block counts per axis
    // grid[x*ny*nz + y*nz + z] = palette index (0 = air, 1..48 = block).
    std::vector<uint8_t> grid;
};

struct VoxelizeOptions {
    int size = 48;                        // blocks along the longest axis
    float conf_thresh = 1.05f;
    float conf_thresh_percentile = 40.0f;
    float ensure_thresh_percentile = 90.0f;
    bool base_fill = true;                 // fill columns down to y=0 with stone
    int max_axis = 64;                     // hard cap per axis
};

// Palette size (air + 48 blocks).
constexpr int VOXEL_PALETTE_SIZE = 49;
// Back the same curated block id list shared by both exporters.
const char* voxelize_block_name(int palette_index);

// Back-project + align + voxelize. Reuses back_project (from reconstruct.hpp)
// and the glb alignment transform. Returns an empty grid (nx=0) on failure.
VoxelGrid voxelize(const std::vector<float>& depth,
                    const std::vector<float>& conf,
                    const std::vector<std::array<float, 9>>& K,
                    const std::vector<std::array<float, 16>>& ext,
                    const std::vector<const uint8_t*>& images_u8,
                    int H, int W, int N, const VoxelizeOptions& opt);

} // namespace da
