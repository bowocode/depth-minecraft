#pragma once
#include "voxelize.hpp"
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
    int data_version = 3955;                // NBT DataVersion (1.21.1); chunk format is
                                            // identical from 1.18+, so the client data-fixes
                                            // this to any 1.18+ version on load.
    const char* version_name = "1.21.1";    // human-readable version in the Version compound
    const char* level_name = "depth-minecraft";
    long seed = 0;                          // world seed (a fixed value for reproducibility)
    int gallery_gap = 6;                    // distance between video frames in write_world_multi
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

// A pre-voxelized sculpture with a world-space placement: the grid is placed so
// its base (grid y=0) sits at world Y = base_y, and its (x=0,z=0) corner sits at
// (origin_x, origin_z). Used to assemble a multi-frame walk-through world from
// several voxel grids without re-running the pipeline.
struct PlacedGrid {
    VoxelGrid grid;     // from voxelize()
    int origin_x = 0;
    int origin_z = 0;
    int base_y = 64;
};

// Assemble several placed voxel grids into one Java Edition world save (one
// region file, one level.dat). Spawn is set in front of the first grid. Used by
// the video path: each sampled frame is a grid placed at increasing Z so the
// player walks through the video timeline. Returns false on I/O error or if no
// grid contributes any block.
bool write_world_multi(const std::string& out_dir,
                       const std::vector<PlacedGrid>& grids,
                       const WorldOptions& opt);

} // namespace da
