#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace da {

// Options controlling the Minecraft .nbt structure export. The structure is
// a vanilla-loadable Minecraft Java Edition structure file (gzip-compressed
// NBT), placeable in-world with a Structure Block or the /place command.
struct MinecraftOptions {
    // Target number of blocks along the longest aligned axis. The other axes
    // scale by aspect ratio, so a non-square image stays non-square. The
    // Minecraft Structure Block caps a loadable region at 48x48x48; the .nbt
    // itself supports larger, but >48 needs /place or a jigsaw loader. Default 48.
    int size = 48;
    // GLB-style adaptive confidence threshold (same semantics as GlbOptions):
    //   lower = percentile(conf, conf_thresh_percentile)
    //   upper = percentile(conf, ensure_thresh_percentile)
    //   thr   = min(max(conf_thresh, lower), upper)
    float conf_thresh = 1.05f;
    float conf_thresh_percentile = 40.0f;
    float ensure_thresh_percentile = 90.0f;
    // When true, every (x,z) column that has at least one surface voxel is
    // filled from its lowest surface block down to the floor (y=0) with
    // "minecraft:stone". This turns the sparse depth surface into a standing
    // relief sculpture instead of floating colored dots.
    bool base_fill = true;
    // NBT DataVersion written into the structure. 3578 == Minecraft 1.20.4;
    // the Structure Block version-migrates older/newer structures fine.
    int data_version = 3578;
    // Hard cap on the number of blocks written (0 = no cap). Surfaces from
    // large images can produce many voxels; this guards pathological cases.
    int max_blocks = 0;
};

// Write a vanilla Minecraft Java Edition .nbt structure (gzip-compressed NBT)
// to `path`. Inputs mirror write_glb(): the depth+pose back-projection is
// reused, the aligned point cloud is voxelized to a block grid, and each
// occupied voxel is colored by quantizing its average source-pixel RGB to the
// nearest block in a curated vanilla palette (wool + concrete + neutrals).
// Returns false on I/O error or empty scene.
bool write_minecraft(const std::string& path,
                     const std::vector<float>& depth,
                     const std::vector<float>& conf,
                     const std::vector<std::array<float, 9>>& K,
                     const std::vector<std::array<float, 16>>& ext,
                     const std::vector<const uint8_t*>& images_u8,
                     int H, int W, int N, const MinecraftOptions& opt);

} // namespace da
