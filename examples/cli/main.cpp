#include "cli.hpp"
#include "engine.hpp"
#include "depth_export.hpp"
#include "pose_export.hpp"
#include "ply_export.hpp"
#include "quantize.hpp"
#include "preprocess.hpp"
#include "glb_export.hpp"
#include "minecraft_export.hpp"
#include "world_export.hpp"
#include "voxelize.hpp"
#include "colmap_export.hpp"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <vector>
#include <string>
#include <utility>
#include <chrono>
#include <filesystem>
static int cmd_info(const std::string& model){
    auto eng = da::Engine::load(model, 1);
    if (!eng){ std::fprintf(stderr, "error: load failed\n"); return 1; }
    const auto& c = eng->config();
    std::printf("checkpoint: %s\nembed_dim: %u\ndepth: %u\nnum_heads: %u\nstatus: loaded ok\n",
                c.checkpoint_name.c_str(), c.embed_dim, c.depth, c.num_heads);
    return 0;
}
static int cmd_depth_multi(const da::cli::Parsed& p, da::Engine& eng){
    // Load all input images.
    std::vector<da::Image> imgs(p.inputs.size());
    for (size_t i = 0; i < p.inputs.size(); ++i){
        if (!da::load_image_rgb(p.inputs[i], imgs[i])){
            std::fprintf(stderr, "error: load image failed: %s\n", p.inputs[i].c_str()); return 1;
        }
    }
    std::vector<da::ViewResult> views; int H, W;
    if (!eng.depth_pose_multi(imgs, views, H, W)){ std::fprintf(stderr, "error: depth_pose_multi failed\n"); return 1; }
    // Output prefix: --out-prefix, else --pfm, else --png, else "out".
    std::string prefix = !p.out_prefix.empty() ? p.out_prefix
                       : !p.output_pfm.empty() ? p.output_pfm
                       : !p.output_png.empty() ? p.output_png : std::string("out");
    for (size_t i = 0; i < views.size(); ++i){
        const auto& r = views[i];
        float dmin = r.depth[0], dmax = r.depth[0];
        for (float v : r.depth){ dmin = std::min(dmin, v); dmax = std::max(dmax, v); }
        std::printf("view %zu: depth %dx%d min=%.4f max=%.4f fx=%.4f fy=%.4f\n",
                    i, W, H, dmin, dmax, r.intr[0], r.intr[4]);
        std::string base = prefix + "_view" + std::to_string(i);
        da::write_pfm(base + ".pfm", r.depth, H, W);
        da::write_depth_png(base + ".png", r.depth, H, W, p.invert);
        da::write_pose_json(base + ".json", r.ext, r.intr);
    }
    return 0;
}
static int cmd_depth_metric(const da::cli::Parsed& p){
    auto eng = da::Engine::load_nested(p.model, p.metric_model, 0);
    if (!eng){ std::fprintf(stderr, "error: load_nested failed\n"); return 1; }
    da::NestedOut out; int H, W;
    if (!eng->depth_metric_path(p.input, out, H, W)){ std::fprintf(stderr, "error: depth_metric failed\n"); return 1; }
    float dmin=out.depth[0], dmax=out.depth[0]; for(float v:out.depth){ dmin=std::min(dmin,v); dmax=std::max(dmax,v);}
    std::printf("metric depth %dx%d min=%.4f max=%.4f scale_factor=%.6f\n", W, H, dmin, dmax, out.scale_factor);
    if(!p.output_pfm.empty()) da::write_pfm(p.output_pfm, out.depth, H, W);
    if(!p.output_png.empty()) da::write_depth_png(p.output_png, out.depth, H, W, p.invert);
    if(!p.output_pose.empty()){
        da::write_pose_json(p.output_pose, out.extrinsics, out.intrinsics);
    }
    return 0;
}
// Bench hook: load once, run depth p.repeat times, print load + per-iter timing,
// and exit. Single-image depth only (no pose/metric/multiview). Gives clean
// inference-only timing without the per-subprocess model reload overhead.
static int cmd_depth_bench(const da::cli::Parsed& p){
    using clk = std::chrono::steady_clock;
    auto t0 = clk::now();
    auto eng = da::Engine::load(p.model, p.n_threads);
    auto t1 = clk::now();
    if (!eng){ std::fprintf(stderr, "error: load failed\n"); return 1; }
    const bool native = !p.legacy_resize;
    const bool with_pose = !p.output_pose.empty();
    std::vector<double> ms; ms.reserve(p.repeat);
    std::vector<float> depth, conf; int H = 0, W = 0;
    std::array<float,12> ext; std::array<float,9> intr;
    for (int it = 0; it < p.repeat; ++it){
        auto a = clk::now();
        bool ok;
        if (with_pose){
            ok = native ? eng->depth_pose_native_path(p.input, depth, conf, ext, intr, H, W)
                        : eng->depth_pose_path(p.input, depth, conf, ext, intr, H, W);
        } else {
            ok = native ? eng->depth_native(p.input, depth, conf, H, W)
                        : eng->depth(p.input, depth, conf, H, W);
        }
        auto b = clk::now();
        if (!ok){ std::fprintf(stderr, "error: %s failed\n", with_pose ? "depth_pose" : "depth"); return 1; }
        ms.push_back(std::chrono::duration<double, std::milli>(b - a).count());
    }
    double load_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::vector<double> sorted = ms; std::sort(sorted.begin(), sorted.end());
    double median = sorted[sorted.size()/2];
    double p90 = sorted[(size_t)(sorted.size()*0.9) < sorted.size() ? (size_t)(sorted.size()*0.9) : sorted.size()-1];
    double minv = sorted.front(), maxv = sorted.back();
    std::printf("bench: out=%dx%d threads=%d load=%.1fms infer=%.1fms/iter "
                "(median over %d, min=%.1f max=%.1f p90=%.1f)\n",
                W, H, p.n_threads > 0 ? p.n_threads : 1, load_ms, median, p.repeat,
                minv, maxv, p90);
    return 0;
}
static std::string basename_of(const std::string& path){
    size_t s = path.find_last_of("/\\");
    return s == std::string::npos ? path : path.substr(s + 1);
}
// Single-image .glb / COLMAP export. Runs the native depth+pose pipeline (the
// deterministic, downsample-free export path), captures the processed-resolution
// RGB uint8 colors, builds the 4x4 extrinsic, and writes the requested artifacts.
static int cmd_depth_export(const da::cli::Parsed& p, da::Engine& eng){
    da::Image img;
    if (!da::load_image_rgb(p.input, img)){
        std::fprintf(stderr, "error: load image failed: %s\n", p.input.c_str()); return 1; }
    std::vector<float> depth, conf; std::array<float,12> ext; std::array<float,9> intr; int H=0, W=0;
    if (!eng.depth_pose_native(img, depth, conf, ext, intr, H, W)){
        std::fprintf(stderr, "error: depth+pose failed (does this model produce camera pose?)\n"); return 1; }
    // Processed-resolution RGB uint8 — identical resize to the model input.
    da::Preprocessed pp; std::vector<uint8_t> rgb_u8;
    if (!da::preprocess_real(img, eng.config(), pp, &rgb_u8) || pp.H != H || pp.W != W){
        std::fprintf(stderr, "error: failed to capture processed image colors\n"); return 1; }
    // 3x4 extrinsic -> 4x4 (append [0,0,0,1]).
    std::array<float,16> ext4{};
    for (int i = 0; i < 12; ++i) ext4[i] = ext[i];
    ext4[12] = 0.f; ext4[13] = 0.f; ext4[14] = 0.f; ext4[15] = 1.f;
    std::vector<std::array<float,9>>  K { intr };
    std::vector<std::array<float,16>> E { ext4 };
    std::vector<const uint8_t*> imgs_u8 { rgb_u8.data() };
    float dmin=depth[0], dmax=depth[0]; for(float v:depth){ dmin=std::min(dmin,v); dmax=std::max(dmax,v);}
    std::printf("depth %dx%d min=%.4f max=%.4f fx=%.4f fy=%.4f\n", W, H, dmin, dmax, intr[0], intr[4]);
    if (!p.output_glb.empty()){
        if (!da::write_glb(p.output_glb, depth, conf, K, E, imgs_u8, H, W, 1, da::GlbOptions{})){
            std::fprintf(stderr, "error: write_glb failed\n"); return 1; }
        std::printf("wrote %s\n", p.output_glb.c_str());
    }
    if (!p.output_minecraft.empty()){
        if (!da::write_minecraft(p.output_minecraft, depth, conf, K, E, imgs_u8, H, W, 1, da::MinecraftOptions{})){
            std::fprintf(stderr, "error: write_minecraft failed\n"); return 1; }
        std::printf("wrote Minecraft structure %s\n", p.output_minecraft.c_str());
    }
    if (!p.output_world.empty()){
        if (!da::write_world(p.output_world, depth, conf, K, E, imgs_u8, H, W, 1, da::WorldOptions{})){
            std::fprintf(stderr, "error: write_world failed\n"); return 1; }
        std::printf("wrote Minecraft world %s\n", p.output_world.c_str());
    }
    if (!p.output_colmap.empty()){
        std::vector<std::string> names { basename_of(p.input) };
        std::vector<std::pair<int,int>> orig_wh { { img.w, img.h } };
        if (!da::write_colmap(p.output_colmap, depth, conf, K, E, imgs_u8, names, orig_wh, H, W, 1, p.colmap_binary)){
            std::fprintf(stderr, "error: write_colmap failed\n"); return 1; }
        std::printf("wrote COLMAP model (%s) to %s\n", p.colmap_binary ? "bin" : "txt", p.output_colmap.c_str());
    }
    if (!p.output_pfm.empty()) da::write_pfm(p.output_pfm, depth, H, W);
    if (!p.output_png.empty()) da::write_depth_png(p.output_png, depth, H, W, p.invert);
    return 0;
}
static int cmd_depth(const da::cli::Parsed& p){
    if (!p.metric_model.empty()) return cmd_depth_metric(p);
    if (p.repeat > 0 && p.inputs.size() <= 1) return cmd_depth_bench(p);
    auto eng = da::Engine::load(p.model, p.n_threads);
    if (!eng){ std::fprintf(stderr, "error: load failed\n"); return 1; }
    if (!p.output_glb.empty() || !p.output_colmap.empty() || !p.output_minecraft.empty() || !p.output_world.empty()){
        if (p.inputs.size() > 1){ std::fprintf(stderr, "error: --glb/--colmap/--minecraft/--world support a single --input only\n"); return 1; }
        return cmd_depth_export(p, *eng);
    }
    if (p.inputs.size() > 1) return cmd_depth_multi(p, *eng);
    // Depth Anything V2 (arch=="depthanything2"): relative/metric depth only.
    if (eng->is_da2()){
        std::vector<float> depth; int H, W;
        if (!eng->depth_relative_path(p.input, depth, H, W)){ std::fprintf(stderr, "error: depth_relative failed\n"); return 1; }
        float dmin=depth.empty()?0:depth[0], dmax=dmin;
        for (float v : depth){ dmin=std::min(dmin,v); dmax=std::max(dmax,v); }
        std::printf("depth %dx%d min=%.4f max=%.4f (da2)\n", W, H, dmin, dmax);
        if(!p.output_pfm.empty()) da::write_pfm(p.output_pfm, depth, H, W);
        if(!p.output_png.empty()) da::write_depth_png(p.output_png, depth, H, W, p.invert);
        return 0;
    }
    // Standalone monocular checkpoint (output_dim==1 + sky head): depth + sky,
    // no conf / pose. Auto-detected from the gguf head metadata.
    if (eng->is_mono()){
        std::vector<float> depth, sky; int H, W;
        if (!eng->depth_mono_path(p.input, depth, sky, H, W)){ std::fprintf(stderr, "error: depth_mono failed\n"); return 1; }
        float dmin=depth[0], dmax=depth[0]; for(float v:depth){ dmin=std::min(dmin,v); dmax=std::max(dmax,v);}
        std::printf("depth %dx%d min=%.4f max=%.4f (mono+sky)\n", W, H, dmin, dmax);
        if(!p.output_pfm.empty()) da::write_pfm(p.output_pfm, depth, H, W);
        if(!p.output_png.empty()) da::write_depth_png(p.output_png, depth, H, W, p.invert);
        if(!p.output_sky.empty()) da::write_pfm(p.output_sky, sky, H, W);
        return 0;
    }
    std::vector<float> depth, conf; int H,W;
    // Default: native-resolution real DA3 resize. --legacy-resize forces the old floor path.
    const bool native = !p.legacy_resize;
    if (p.ray_pose && p.output_pose.empty()){
        std::fprintf(stderr, "error: --ray-pose requires --pose <out.json>\n"); return 1;
    }
    if (!p.output_pose.empty()){
        std::array<float,12> ext; std::array<float,9> intr;
        bool ok;
        if (p.ray_pose){
            if (!eng->has_aux()){
                std::fprintf(stderr, "error: --ray-pose needs an aux-bearing GGUF (convert with --with-aux)\n");
                return 1;
            }
            ok = eng->depth_pose_rays_native_path(p.input, depth, conf, ext, intr, H, W);
        } else {
            ok = native ? eng->depth_pose_native_path(p.input, depth, conf, ext, intr, H, W)
                        : eng->depth_pose_path(p.input, depth, conf, ext, intr, H, W);
        }
        if (!ok){ std::fprintf(stderr, "error: depth_pose failed\n"); return 1; }
        std::printf("pose%s: fx=%.4f fy=%.4f cx=%.4f cy=%.4f\n", p.ray_pose ? " (ray)" : "",
                    intr[0], intr[4], intr[2], intr[5]);
        if (!da::write_pose_json(p.output_pose, ext, intr)){ std::fprintf(stderr, "error: write pose json failed\n"); return 1; }
    } else {
        bool ok = native ? eng->depth_native(p.input, depth, conf, H, W)
                         : eng->depth(p.input, depth, conf, H, W);
        if (!ok){ std::fprintf(stderr, "error: depth failed\n"); return 1; }
    }
    float dmin=depth[0], dmax=depth[0]; for(float v:depth){ dmin=std::min(dmin,v); dmax=std::max(dmax,v);}
    std::printf("depth %dx%d min=%.4f max=%.4f\n", W, H, dmin, dmax);
    if(!p.output_pfm.empty()) da::write_pfm(p.output_pfm, depth, H, W);
    if(!p.output_png.empty()) da::write_depth_png(p.output_png, depth, H, W, p.invert);
    return 0;
}
static int cmd_reconstruct(const da::cli::Parsed& p){
    auto eng = da::Engine::load(p.model, 0);
    if (!eng){ std::fprintf(stderr, "error: load failed\n"); return 1; }
    da::Gaussians g; int H, W;
    if (!eng->reconstruct_path(p.input, g, H, W)){ std::fprintf(stderr, "error: reconstruct failed\n"); return 1; }
    std::printf("reconstructed %d gaussians (%dx%d)\n", g.N, W, H);
    if (!da::write_gaussian_ply(p.output_ply, g)){ std::fprintf(stderr, "error: write ply failed\n"); return 1; }
    std::printf("wrote %s\n", p.output_ply.c_str());
    return 0;
}
static int cmd_quantize(const da::cli::Parsed& p){
    if(!da::quantize_gguf(p.q_in, p.q_out, p.q_type)){ std::fprintf(stderr,"error: quantize failed\n"); return 1; }
    std::printf("wrote %s (%s)\n", p.q_out.c_str(), p.q_type.c_str());
    return 0;
}

// video -> walk-through Minecraft world. Extracts frames with ffmpeg (runtime
// dep), runs the same depth+pose+voxelize pipeline per frame, and places each
// frame's sculpture at increasing world Z so walking forward = walking through
// the video timeline.
static int cmd_video(const da::cli::Parsed& p){
    // ffmpeg is required for frame extraction.
    if (std::system("ffmpeg -version > /dev/null 2>&1") != 0){
        std::fprintf(stderr, "error: ffmpeg not found on PATH (needed to extract video frames)\n"); return 1;
    }
    auto eng = da::Engine::load(p.model, p.n_threads);
    if (!eng){ std::fprintf(stderr, "error: load failed\n"); return 1; }

    // Temp dir for extracted frames.
    std::filesystem::path tmp = std::filesystem::temp_directory_path() / "dm-video-frames";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    std::string tmps = tmp.string();
    // Escape the input path for the shell minimally (wrap in single quotes,
    // doubling any embedded single quotes).
    auto shell_escape = [](const std::string& s){
        std::string out = "'";
        for (char c : s){ if (c == '\'') out += "'\\''"; else out += c; }
        out += "'";
        return out;
    };
    char vf[256];
    if (p.video_width > 0)
        std::snprintf(vf, sizeof(vf), "scale=%d:-2,fps=%d", p.video_width, std::max(p.video_fps,1));
    else
        std::snprintf(vf, sizeof(vf), "fps=%d", std::max(p.video_fps,1));
    std::string cmd = "ffmpeg -y -v error -i " + shell_escape(p.input) +
                     " -vf \"" + vf + "\" \"" + tmps + "/f%04d.png\"";
    if (std::system(cmd.c_str()) != 0){
        std::fprintf(stderr, "error: ffmpeg frame extraction failed\n"); return 1;
    }
    // Collect frame paths in order.
    std::vector<std::string> frames;
    for (auto& e : std::filesystem::directory_iterator(tmp)){
        if (e.path().extension() == ".png") frames.push_back(e.path().string());
    }
    std::sort(frames.begin(), frames.end());
    if (frames.empty()){ std::fprintf(stderr, "error: no frames extracted\n"); return 1; }
    std::printf("extracted %zu frames\n", frames.size());

    // Per-frame depth+pose+voxelize. Each frame placed at increasing Z (a
    // walk-through gallery). Margin keeps everything in region (0,0).
    da::VoxelizeOptions vopt;
    vopt.size = std::min(p.video_size, 48);
    vopt.base_fill = true;
    vopt.max_axis = 48;
    const int baseY = 64;
    const int originX = 32;          // left margin
    int curZ = 32;                    // start Z, grows per frame
    const int gap = std::max(p.video_gap, 1);

    std::vector<da::PlacedGrid> grids;
    for (size_t i = 0; i < frames.size(); ++i){
        da::Image img;
        if (!da::load_image_rgb(frames[i], img)){
            std::fprintf(stderr, "warn: skip unreadable frame %s\n", frames[i].c_str()); continue; }
        std::vector<float> depth, conf; std::array<float,12> ext; std::array<float,9> intr; int H=0,W=0;
        if (!eng->depth_pose_native(img, depth, conf, ext, intr, H, W)){
            std::fprintf(stderr, "warn: depth+pose failed on frame %zu\n", i); continue; }
        da::Preprocessed pp; std::vector<uint8_t> rgb_u8;
        if (!da::preprocess_real(img, eng->config(), pp, &rgb_u8) || pp.H != H || pp.W != W){
            std::fprintf(stderr, "warn: preprocess failed on frame %zu\n", i); continue; }
        std::array<float,16> ext4{};
        for (int k = 0; k < 12; ++k) ext4[k] = ext[k];
        ext4[12]=0; ext4[13]=0; ext4[14]=0; ext4[15]=1;
        std::vector<std::array<float,9>>  K { intr };
        std::vector<std::array<float,16>> E { ext4 };
        std::vector<const uint8_t*> imgs_u8 { rgb_u8.data() };
        da::VoxelGrid g = da::voxelize(depth, conf, K, E, imgs_u8, H, W, 1, vopt);
        if (g.nx == 0){ std::fprintf(stderr, "warn: empty voxel grid on frame %zu\n", i); continue; }
        da::PlacedGrid pg;
        pg.grid = std::move(g);
        pg.origin_x = originX;
        pg.origin_z = curZ;
        pg.base_y = baseY;
        grids.push_back(std::move(pg));
        std::printf("  frame %zu/%zu: %dx%dx%d blocks\n", i+1, frames.size(),
                    grids.back().grid.nx, grids.back().grid.ny, grids.back().grid.nz);
        curZ += grids.back().grid.nz + gap;
    }
    if (grids.empty()){ std::fprintf(stderr, "error: no usable frames\n"); return 1; }

    da::WorldOptions wopt;
    wopt.data_version = 3578;
    wopt.level_name = "depth-minecraft video";
    if (!da::write_world_multi(p.output_world_dir, grids, wopt)){
        std::fprintf(stderr, "error: write_world_multi failed\n"); return 1; }
    std::printf("wrote walk-through world %s (%zu frames)\n", p.output_world_dir.c_str(), grids.size());
    // Best-effort cleanup of temp frames.
    std::filesystem::remove_all(tmp, ec);
    return 0;
}
int main(int argc, char** argv){
    auto p = da::cli::parse(argc, argv);
    if (!p.error.empty()){ std::fprintf(stderr, "error: %s\n", p.error.c_str()); da::cli::print_help(); return 1; }
    using S = da::cli::Sub;
    switch (p.sub){
        case S::Info: return cmd_info(p.model);
        case S::Depth: return cmd_depth(p);
        case S::Reconstruct: return cmd_reconstruct(p);
        case S::Quantize: return cmd_quantize(p);
        case S::Video: return cmd_video(p);
        case S::Help: da::cli::print_help(); return 0;
        default: da::cli::print_help(); return 1;
    }
}
