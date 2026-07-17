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
#include <fstream>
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
    if (std::getenv("DM_DEBUG_RGB")) {
        long n=(long)H*W; long sR=0,sG=0,sB=0;
        for (long k=0;k<n;++k){ sR+=rgb_u8[3*k+0]; sG+=rgb_u8[3*k+1]; sB+=rgb_u8[3*k+2]; }
        std::fprintf(stderr,"[DM_DEBUG] rgb_u8 %dx%d mean RGB=(%ld,%ld,%ld) first9=",W,H,sR/n,sG/n,sB/n);
        for(int k=0;k<9;k++) std::fprintf(stderr,"%d ",rgb_u8[k]);
        std::fprintf(stderr,"\n");
        std::vector<uint8_t> raw((size_t)H*W*3);
        std::copy(rgb_u8.begin(),rgb_u8.end(),raw.begin());
        std::ofstream df("/tmp/dm_debug_rgb_u8.bin",std::ios::binary);
        df.write((const char*)raw.data(),(std::streamsize)raw.size());
        // conf + depth stats and per-quartile color, to find what survives.
        if (!conf.empty()){
            long nf=n; double cs=0,cmin=1e9,cmax=-1e9;
            for(long k=0;k<nf;k++){cs+=conf[k]; if(conf[k]<cmin)cmin=conf[k]; if(conf[k]>cmax)cmax=conf[k];}
            std::fprintf(stderr,"[DM_DEBUG] conf min=%.4f max=%.4f mean=%.4f\n",cmin,cmax,cs/nf);
            // color of low-conf vs high-conf pixels
            std::vector<std::pair<float,int>> ci(nf);
            for(long k=0;k<nf;k++) ci[k]={conf[k],(int)k};
            std::sort(ci.begin(),ci.end());
            auto quart=[&](double p){ return ci[(size_t)(p*(nf-1))].first; };
            float q25=quart(0.25),q50=quart(0.5),q75=quart(0.75),q90=quart(0.9);
            std::fprintf(stderr,"[DM_DEBUG] conf pct: 25=%.3f 50=%.3f 75=%.3f 90=%.3f\n",q25,q50,q75,q90);
            auto meanrgb=[&](auto pred){ long s0=0,s1=0,s2=0,c=0;
                for(long k=0;k<nf;k++) if(pred(conf[k])){s0+=rgb_u8[3*k];s1+=rgb_u8[3*k+1];s2+=rgb_u8[3*k+2];c++;}
                return std::make_tuple(c,s0/(c?c:1),s1/(c?c:1),s2/(c?c:1)); };
            for(auto [lab,p] : std::vector<std::pair<std::string,float>>{{"conf<0.5",0.5f},{"conf<q50",q50},{"conf>=q50",q50}}){
                auto [c,r,g,b] = (lab.find("<q50")!=std::string::npos) ? meanrgb([&](float x){return x<q50;}) : meanrgb([&](float x){return x>=p;});
                std::fprintf(stderr,"[DM_DEBUG] %s: n=%ld mean=(%ld,%ld,%ld)\n",lab.c_str(),c,r,g,b);
            }
        }
    }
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
    vopt.size = std::max(p.video_size, 16);
    vopt.base_fill = false;           // floating relief only — frames stand upright
    vopt.max_axis = 256;              // world save has no Structure-Block 48 cap
    vopt.keep_all = true;             // keep every pixel with valid depth so the
                                      // relief reproduces the whole frame (the
                                      // low-confidence sky/bright regions are part
                                      // of the scene, not noise to filter out).
    const int baseY = 0;              // floor at y=0; void world spans -64..320
    const int originX = 16;           // horizontal margin (frames are wide)
    int curZ = 16;                    // start Z, grows per frame
    const int gap = std::max(p.video_gap, 1);

    std::vector<da::PlacedGrid> grids;
    // Optional per-frame front-face dump for crosscheck against the source
    // frames. The face the player sees walking +Z through a frame is, at
    // each (x,y), the color of the occupied voxel at the smallest Z. We emit
    // that as raw RGB so a Python pass can render it beside the source frame.
    std::string facesDir = p.video_faces_dir;
    if (!facesDir.empty()){
        std::error_code ec2;
        std::filesystem::create_directories(facesDir, ec2);
    }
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
        // Before reorientation: dump the raw (pre-reorient) grid so we can
        // analyze which axis maps to image rows/columns.
        if (std::getenv("DM_DEBUG_VOX")) {
            char vp[512]; std::snprintf(vp,sizeof(vp),"%s/grid%04zu.bin",facesDir.c_str(),i+1);
            std::ofstream gf(vp,std::ios::binary);
            uint32_t hdr[3]={(uint32_t)g.nx,(uint32_t)g.ny,(uint32_t)g.nz};
            gf.write((const char*)hdr,12);
            gf.write((const char*)g.grid.data(),(std::streamsize)g.grid.size());
        }
        g = da::reorient_video_frame(g);
        // Dump the front face (min-Z slice) as raw RGB for crosscheck. The grid
        // is indexed [x*ny*nz + y*nz + z]; for each (x,y) take the smallest z
        // with a non-air cell and emit that block's curated color.
        if (!facesDir.empty()){
            const int nx = g.nx, ny = g.ny, nz = g.nz;
            // Row-major image: width=nx, height=ny. The post-reorient grid has
            // Y = image height, so row index equals voxel y directly.
            std::vector<uint8_t> face((size_t)nx * ny * 3, 0);
            for (int y = 0; y < ny; ++y) {
                for (int x = 0; x < nx; ++x) {
                    uint8_t r = 0, gr = 0, b = 0;
                    for (int z = 0; z < nz; ++z) {
                        uint8_t s = g.grid[(size_t)x * ny * nz + (size_t)y * nz + z];
                        if (s == 0) continue;
                        if (da::voxelize_block_rgb(s, r, gr, b)) break;
                    }
                    size_t dst = ((size_t)y * nx + x) * 3;
                    face[dst + 0] = r; face[dst + 1] = gr; face[dst + 2] = b;
                }
            }
            char fp[512];
            std::snprintf(fp, sizeof(fp), "%s/f%04zu.bin", facesDir.c_str(), i + 1);
            std::ofstream f(fp, std::ios::binary);
            if (f){
                uint32_t hdr[2] = { (uint32_t)nx, (uint32_t)ny }; // width, height
                f.write((const char*)hdr, 8);
                f.write((const char*)face.data(), (std::streamsize)face.size());
            }
        }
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
    wopt.level_name = "depth-minecraft video";
    wopt.gallery_gap = gap;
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
