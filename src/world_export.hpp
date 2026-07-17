#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace da {

// Options for the world-save exporter. Writes a full Java Edition world
// directory (region/r.X.Z.mca + level.dat + session.lock) the user just opens
// in Minecraft — no commands, no mods, no Structure Block. The sculpture is
// placed so its base sits at `base_y` and is centered on the X/Z origin; the
// spawn point is set just in front of it.
struct WorldOptions {
    int size = 48;                         // blocks along the longest axis (per-axis capped at max_axis)
    float conf_thresh = 1.05f;
    float conf_thresh_percentile = 40.0f;
    float ensure_thresh_percentile = 90.0f;
    bool base_fill = true;                  // fill columns down to the base with stone
    int max_axis = 64;                      // hard cap per axis
    int base_y = 64;                        // world Y of the sculpture's base (floor)
    int data_version = 3578;                // NBT DataVersion (1.20.4)
    const char* level_name = "depth-minecraft";
    long seed = 0;                          // world seed (a fixed value for reproducibility)
};

// Write a vanilla Minecraft Java Edition world save to `out_dir` (created if
// needed). Inputs mirror write_minecraft()/write_glb(): the same back-projection
// + alignment + voxelization, emitted as a region file + level.dat instead of a
// .nbt. Returns false on I/O error or empty scene.
bool write_world(const std::string& out_dir,
                 const std::vector<float>& depth,
                 const std::vector<float>& conf,
                 const std::vector<std::array<float, 9>>& K,
                 const std::vector<std::array<float, 16>>& ext,
                 const std::vector<const uint8_t*>& images_u8,
                 int H, int W, int N, const WorldOptions& opt);

} // namespace da
