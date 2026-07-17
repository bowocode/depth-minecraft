#include "world_export.hpp"
#include "voxelize.hpp"
#include "nbt.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#include <sys/stat.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#endif

namespace da {

namespace {
using nbt::Tag;

bool make_dir(const std::string& p) {
#ifdef _WIN32
    return _mkdir(p.c_str()) == 0 || errno == EEXIST;
#else
    return ::mkdir(p.c_str(), 0755) == 0 || errno == EEXIST;
#endif
}
bool path_exists(const std::string& p) {
    struct stat st;
    return ::stat(p.c_str(), &st) == 0;
}
bool make_dirs(const std::string& p) {
    if (p.empty()) return false;
    if (path_exists(p)) return true;
    std::string cur;
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '/' || p[i] == '\\') {
            if (!cur.empty() && !path_exists(cur)) make_dir(cur);
        }
        cur += p[i];
    }
    return make_dir(p);
}

// ---- Block-state palette helpers (per section) ----------------------------
// A section's block_states.palette is a list of {Name, Properties?}. Our blocks
// are all plain (no Properties), so entries are just {Name:String}.

// Emit one palette entry compound into `out` for the given block id.
void emit_palette_entry(std::vector<uint8_t>& out, const char* name) {
    nbt::put_name(out, Tag::STRING, "Name");
    nbt::put_string(out, name);
    nbt::put_u8(out, Tag::END);
}

// Pack 4096 palette indices into a long array using `bits` bits per index,
// little-endian within each 64-bit long, no cross-element packing (each new
// index starts at the low bit of the next long if it doesn't fully fit).
// YZX block order: index = y*256 + z*16 + x  (y outer).
void pack_indices(std::vector<uint8_t>& out, const std::vector<int>& idx4096, int bits) {
    nbt::put_name(out, Tag::LONG_ARRAY, "data");
    // number of longs = ceil(4096 * bits / 64), but with no-cross-element packing
    // each index that doesn't fit starts fresh, so a long holds floor(64/bits)
    // indices and we need ceil(4096 / floor(64/bits)) longs.
    int per_long = 64 / bits;            // bits<=64, per_long>=1
    int nlongs = (4096 + per_long - 1) / per_long;
    nbt::put_i32(out, nlongs);           // array length (number of longs)
    std::vector<uint64_t> longs(nlongs, 0);
    int li = 0, bit = 0;
    for (int v : idx4096) {
        if (bit + bits > 64) { li++; bit = 0; }
        uint64_t mask = (bits >= 64) ? ~0ull : ((1ull << bits) - 1);
        longs[li] |= ((uint64_t)(v & mask)) << bit;
        bit += bits;
    }
    for (uint64_t L : longs)
        for (int i = 7; i >= 0; --i) out.push_back((uint8_t)((L >> (8 * i)) & 0xFF));
}

// Build one section compound: { Y:Byte, block_states:{palette,data} , biomes:{palette,data} }.
// `cells` are the 4096 block-state indices in YZX order (y*256+z*16+x). Each
// cell is a palette index into the global voxel palette (0 = air).
void emit_section(std::vector<uint8_t>& out, int8_t sectionY,
                  const std::vector<int>& cells) {
    // Build a per-section palette (unique block ids present) + remap cells.
    // Air (global index 0) is ALWAYS section palette index 0, matching the
    // Minecraft convention tools rely on, regardless of encounter order.
    std::unordered_map<int, int> remap;        // global voxel-palette idx -> section idx
    std::vector<const char*> pal;              // section palette block ids
    remap[0] = 0;
    pal.push_back("minecraft:air");
    auto add = [&](int gidx) -> int {
        auto it = remap.find(gidx);
        if (it != remap.end()) return it->second;
        int sidx = (int)pal.size();
        remap[gidx] = sidx;
        pal.push_back(gidx == 0 ? "minecraft:air" : voxelize_block_name(gidx));
        return sidx;
    };
    std::vector<int> idx4096(4096);
    for (int i = 0; i < 4096; ++i) idx4096[i] = add(cells[i]);

    // Section compound.
    nbt::put_name(out, Tag::BYTE, "Y"); nbt::put_i8(out, sectionY);

    // block_states
    nbt::put_name(out, Tag::COMPOUND, "block_states");
    nbt::put_name(out, Tag::LIST, "palette");
    nbt::put_u8(out, Tag::COMPOUND);            // element type
    nbt::put_i32(out, (int32_t)pal.size());
    for (const char* nm : pal) emit_palette_entry(out, nm);
    if (pal.size() > 1) {
        int bits = 4;
        while ((1 << bits) < (int)pal.size()) bits++;
        pack_indices(out, idx4096, bits);
    }
    nbt::put_u8(out, Tag::END);                 // end block_states

    // biomes: single biome (plains), so no data array needed.
    nbt::put_name(out, Tag::COMPOUND, "biomes");
    nbt::put_name(out, Tag::LIST, "palette");
    nbt::put_u8(out, Tag::STRING);
    nbt::put_i32(out, 1);
    nbt::put_string(out, "minecraft:plains");
    nbt::put_u8(out, Tag::END);                 // end biomes
    nbt::put_u8(out, Tag::END);                 // end section
}

// Compute the WORLD_SURFACE heightmap (highest non-air block y per (x,z) column
// within the chunk, over 0..383 world Y). Returns 256 packed entries as a long
// array (9 bits each, little-endian, no cross-element packing).
void emit_heightmaps(std::vector<uint8_t>& out, const std::vector<int>& heightSurface /*256, world Y or -1*/) {
    nbt::put_name(out, Tag::COMPOUND, "Heightmaps");
    nbt::put_name(out, Tag::LONG_ARRAY, "WORLD_SURFACE");
    // 256 values * 9 bits; per_long = floor(64/9)=7; nlongs = ceil(256/7)=37.
    int bits = 9, per_long = 64 / bits, nlongs = (256 + per_long - 1) / per_long;
    nbt::put_i32(out, nlongs);
    std::vector<uint64_t> longs(nlongs, 0);
    int li = 0, bit = 0;
    for (int h : heightSurface) {
        if (bit + bits > 64) { li++; bit = 0; }
        longs[li] |= ((uint64_t)(h & 0x1FF)) << bit;
        bit += bits;
    }
    for (uint64_t L : longs)
        for (int i = 7; i >= 0; --i) out.push_back((uint8_t)((L >> (8 * i)) & 0xFF));
    nbt::put_u8(out, Tag::END); // end Heightmaps compound
}

// Serialize a chunk NBT to `out` (the raw, uncompressed NBT bytes).
// sections: map from section Y index (e.g. -4..19) to 4096 cells (YZX).
// cx, cz: absolute chunk coordinates.
// The chunk spans world Y [-64..319] => section Y [-4..19] (24 sections). We
// only emit sections that contain at least one non-air block; Minecraft treats
// missing sections as air.
void serialize_chunk(std::vector<uint8_t>& out, int cx, int cz,
                     const std::unordered_map<int, std::vector<int>>& sections,
                     const std::vector<int>& heightSurface, int data_version) {
    nbt::put_u8(out, Tag::COMPOUND); nbt::put_string(out, "");   // root ""
    nbt::put_name(out, Tag::INT, "DataVersion"); nbt::put_i32(out, data_version);
    nbt::put_name(out, Tag::INT, "xPos"); nbt::put_i32(out, cx);
    nbt::put_name(out, Tag::INT, "zPos"); nbt::put_i32(out, cz);
    nbt::put_name(out, Tag::INT, "yPos"); nbt::put_i32(out, -4);  // lowest section
    nbt::put_name(out, Tag::STRING, "Status"); nbt::put_string(out, "minecraft:full");
    nbt::put_name(out, Tag::LONG, "LastUpdate"); nbt::put_i64(out, 0);
    nbt::put_name(out, Tag::LONG, "InhabitedTime"); nbt::put_i64(out, 0);

    // sections: list of section compounds.
    nbt::put_name(out, Tag::LIST, "sections");
    nbt::put_u8(out, Tag::COMPOUND);            // element type
    nbt::put_i32(out, (int32_t)sections.size());
    for (const auto& kv : sections) {
        // Section Y must fit a byte; range -4..19.
        emit_section(out, (int8_t)kv.first, kv.second);
    }

    emit_heightmaps(out, heightSurface);

    // block_entities / block_ticks / fluid_ticks: empty lists (optional but
    // some loaders expect them; Status=full usually omits). We omit them.

    nbt::put_u8(out, Tag::END);                 // end root
}

// Write a region (.mca) file with the given chunks. chunks: map of (cx,cz)
// (chunk coords within this region, 0..31 each) -> raw NBT bytes.
bool write_region(const std::string& path,
                  const std::map<std::pair<int,int>, std::vector<uint8_t>>& chunks) {
    // Header: 1024 location entries + 1024 timestamp entries (8192 bytes total).
    std::vector<uint8_t> file(8192, 0);
    std::vector<uint32_t> timestamps(1024, 0);
    // Append each chunk: [4-byte length][1-byte comp type=2 zlib][zlib NBT],
    // padded to a multiple of 4096 (the padded bytes are NOT in the length).
    for (const auto& kv : chunks) {
        int cx = kv.first.first, cz = kv.first.second;
        int idx = cx + 32 * cz;
        std::vector<uint8_t> zlib;
        nbt::zlib(kv.second, zlib);
        size_t unpadded = 1 + zlib.size();               // comp-type byte + payload
        // The on-disk record = 4-byte length + comp byte + zlib. Pad the whole
        // record (length+data) to a multiple of 4096 so the next chunk starts on
        // a sector boundary.
        size_t record = 4 + unpadded;
        size_t padded = ((record + 4095) / 4096) * 4096;
        if (padded < 4096) padded = 4096;
        size_t offset = file.size();
        uint32_t len = (uint32_t)unpadded;
        for (int i = 3; i >= 0; --i) file.push_back((uint8_t)((len >> (8 * i)) & 0xFF));
        file.push_back(2);                                // zlib
        file.insert(file.end(), zlib.begin(), zlib.end());
        file.insert(file.end(), padded - record, 0);     // pad to sector
        size_t sector_offset = offset / 4096;
        size_t sector_count = padded / 4096;
        uint32_t loc = ((uint32_t)sector_offset << 8) | (uint8_t)sector_count;
        file[idx * 4 + 0] = (uint8_t)((loc >> 24) & 0xFF);
        file[idx * 4 + 1] = (uint8_t)((loc >> 16) & 0xFF);
        file[idx * 4 + 2] = (uint8_t)((loc >> 8) & 0xFF);
        file[idx * 4 + 3] = (uint8_t)(loc & 0xFF);
        timestamps[idx] = 1;                              // nonzero timestamp
    }
    for (int i = 0; i < 1024; ++i) {
        uint32_t t = timestamps[i];
        file[4096 + i*4 + 0] = (uint8_t)((t >> 24) & 0xFF);
        file[4096 + i*4 + 1] = (uint8_t)((t >> 16) & 0xFF);
        file[4096 + i*4 + 2] = (uint8_t)((t >> 8) & 0xFF);
        file[4096 + i*4 + 3] = (uint8_t)(t & 0xFF);
    }
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write((const char*)file.data(), (std::streamsize)file.size());
    return f.good();
}

// Serialize level.dat (gzip-wrapped NBT root = Compound("Data")).
void serialize_level_dat(std::vector<uint8_t>& gz_out, const WorldOptions& opt,
                         int spawnX, int spawnY, int spawnZ) {
    std::vector<uint8_t> n;
    nbt::put_u8(n, Tag::COMPOUND); nbt::put_string(n, "");       // root (Data is inside)

    // Data compound.
    nbt::put_name(n, Tag::COMPOUND, "Data");

    nbt::put_name(n, Tag::INT, "DataVersion"); nbt::put_i32(n, opt.data_version);
    nbt::put_name(n, Tag::STRING, "LevelName"); nbt::put_string(n, opt.level_name);
    nbt::put_name(n, Tag::INT, "GameType"); nbt::put_i32(n, 1);   // creative
    nbt::put_name(n, Tag::BYTE, "allowCommands"); nbt::put_i8(n, 1);
    nbt::put_name(n, Tag::BYTE, "initialized"); nbt::put_i8(n, 1);
    nbt::put_name(n, Tag::LONG, "LastPlayed"); nbt::put_i64(n, 0);
    nbt::put_name(n, Tag::LONG, "Time"); nbt::put_i64(n, 0);
    nbt::put_name(n, Tag::LONG, "DayTime"); nbt::put_i64(n, 0);
    nbt::put_name(n, Tag::INT, "SpawnX"); nbt::put_i32(n, spawnX);
    nbt::put_name(n, Tag::INT, "SpawnY"); nbt::put_i32(n, spawnY);
    nbt::put_name(n, Tag::INT, "SpawnZ"); nbt::put_i32(n, spawnZ);
    nbt::put_name(n, Tag::BYTE, "hardcore"); nbt::put_i8(n, 0);
    nbt::put_name(n, Tag::BYTE, "DifficultyLocked"); nbt::put_i8(n, 0);
    nbt::put_name(n, Tag::BYTE, "Difficulty"); nbt::put_i8(n, 2); // peaceful=0 normal=2
    nbt::put_name(n, Tag::INT, "clearWeatherTime"); nbt::put_i32(n, 0);
    nbt::put_name(n, Tag::INT, "rainTime"); nbt::put_i32(n, 0);
    nbt::put_name(n, Tag::BYTE, "raining"); nbt::put_i8(n, 0);
    nbt::put_name(n, Tag::INT, "thunderTime"); nbt::put_i32(n, 0);
    nbt::put_name(n, Tag::BYTE, "thundering"); nbt::put_i8(n, 0);
    nbt::put_name(n, Tag::FLOAT, "SpawnAngle"); nbt::put_f32(n, 0.0f);
    // The classic "level format version" marker; 19133 == the modern NBT
    // region-based format. The LevelProperties codec reads this.
    nbt::put_name(n, Tag::INT, "version"); nbt::put_i32(n, 19133);

    // World border defaults (codec expects these in 1.20+).
    nbt::put_name(n, Tag::DOUBLE, "BorderSize"); nbt::put_f64(n, 59999968.0);
    nbt::put_name(n, Tag::DOUBLE, "BorderCenterX"); nbt::put_f64(n, 0.0);
    nbt::put_name(n, Tag::DOUBLE, "BorderCenterZ"); nbt::put_f64(n, 0.0);
    nbt::put_name(n, Tag::DOUBLE, "BorderSafeZone"); nbt::put_f64(n, 5.0);
    nbt::put_name(n, Tag::DOUBLE, "BorderDamagePerBlock"); nbt::put_f64(n, 0.2);
    nbt::put_name(n, Tag::DOUBLE, "BorderSizeLerpTarget"); nbt::put_f64(n, 59999968.0);
    nbt::put_name(n, Tag::LONG, "BorderSizeLerpTime"); nbt::put_i64(n, 0);
    nbt::put_name(n, Tag::DOUBLE, "BorderWarningBlocks"); nbt::put_f64(n, 5.0);
    nbt::put_name(n, Tag::DOUBLE, "BorderWarningTime"); nbt::put_f64(n, 15.0);
    // WanderingTrader fields the codec reads.
    nbt::put_name(n, Tag::INT, "WanderingTraderSpawnDelay"); nbt::put_i32(n, 0);
    nbt::put_name(n, Tag::INT, "WanderingTraderSpawnChance"); nbt::put_i32(n, 50);
    // Empty lists the codec expects.
    nbt::put_name(n, Tag::LIST, "ServerBrands");
    nbt::put_u8(n, Tag::STRING); nbt::put_i32(n, 0);
    nbt::put_name(n, Tag::LIST, "ScheduledEvents");
    nbt::put_u8(n, Tag::END);   nbt::put_i32(n, 0); // empty list, element type = TAG_End (matches vanilla)
    nbt::put_name(n, Tag::COMPOUND, "CustomBossEvents"); nbt::put_u8(n, Tag::END);
    nbt::put_name(n, Tag::COMPOUND, "DataPacks");
    nbt::put_name(n, Tag::LIST, "Enabled");  nbt::put_u8(n, Tag::STRING); nbt::put_i32(n, 0);
    nbt::put_name(n, Tag::LIST, "Disabled"); nbt::put_u8(n, Tag::STRING); nbt::put_i32(n, 0);
    nbt::put_u8(n, Tag::END); // end DataPacks
    nbt::put_name(n, Tag::COMPOUND, "GameRules"); nbt::put_u8(n, Tag::END);
    nbt::put_name(n, Tag::BYTE, "WasModded"); nbt::put_i8(n, 0);
    nbt::put_name(n, Tag::COMPOUND, "DragonFight");
    nbt::put_name(n, Tag::BYTE, "DragonKilled"); nbt::put_i8(n, 0);
    nbt::put_name(n, Tag::BYTE, "PreviouslyKilled"); nbt::put_i8(n, 0);
    nbt::put_name(n, Tag::BYTE, "NeedsStateScanning"); nbt::put_i8(n, 1);
    nbt::put_name(n, Tag::INT_ARRAY, "Gateways"); nbt::put_i32(n, 0);
    nbt::put_u8(n, Tag::END); // end DragonFight

    // Version (matches the vanilla LevelVersion codec).
    nbt::put_name(n, Tag::COMPOUND, "Version");
    nbt::put_name(n, Tag::INT, "Id"); nbt::put_i32(n, opt.data_version);
    nbt::put_name(n, Tag::STRING, "Name"); nbt::put_string(n, opt.version_name);
    nbt::put_name(n, Tag::STRING, "Series"); nbt::put_string(n, "main");
    nbt::put_name(n, Tag::BYTE, "Snapshot"); nbt::put_i8(n, 0);
    nbt::put_u8(n, Tag::END);

    // WorldGenSettings (1.16+). Schema matches a vanilla-generated world: each
    // dimension's generator uses a preset STRING for settings (not an inline
    // compound) and a multi_noise biome_source with a preset STRING — this is
    // what the codec deserializes without error.
    nbt::put_name(n, Tag::COMPOUND, "WorldGenSettings");
    nbt::put_name(n, Tag::BYTE, "generate_features"); nbt::put_i8(n, 1);
    nbt::put_name(n, Tag::LONG, "seed"); nbt::put_i64(n, opt.seed);
    nbt::put_name(n, Tag::BYTE, "bonus_chest"); nbt::put_i8(n, 0);
    nbt::put_name(n, Tag::COMPOUND, "dimensions");

    // Overworld: a flat generator with the VOID preset (empty layers). This
    // generates NO terrain, so unexplored chunks stay pure air — our floor +
    // frames are the only blocks in the world. (A minecraft:noise overworld
    // would fill surrounding chunks with plains terrain that visually clashes
    // with the sculpture.) The flat generator has NO biome_source; its
    // settings is a compound (FlatChunkGeneratorConfig), not a string.
    {
        nbt::put_name(n, Tag::COMPOUND, "minecraft:overworld");
        nbt::put_name(n, Tag::STRING, "type"); nbt::put_string(n, "minecraft:overworld");
        nbt::put_name(n, Tag::COMPOUND, "generator");
        nbt::put_name(n, Tag::STRING, "type"); nbt::put_string(n, "minecraft:flat");
        nbt::put_name(n, Tag::COMPOUND, "settings");
        nbt::put_name(n, Tag::BYTE, "features"); nbt::put_i8(n, 0);
        nbt::put_name(n, Tag::STRING, "biome"); nbt::put_string(n, "minecraft:plains");
        nbt::put_name(n, Tag::LIST, "layers");
        nbt::put_u8(n, Tag::END);   nbt::put_i32(n, 0);  // empty list, elem type = TAG_End
        nbt::put_name(n, Tag::LIST, "structure_overrides");
        nbt::put_u8(n, Tag::STRING); nbt::put_i32(n, 0);
        nbt::put_name(n, Tag::BYTE, "lakes"); nbt::put_i8(n, 0);
        nbt::put_u8(n, Tag::END); // end settings
        nbt::put_u8(n, Tag::END); // end generator
        nbt::put_u8(n, Tag::END); // end dimension
    }

    // helper to emit one noise dimension: {type, generator:{type, biome_source, settings}}.
    // The End uses a special biome_source type "minecraft:the_end" with NO preset
    // field; the Nether uses multi_noise + a preset STRING.
    auto emit_dim = [&](const char* dim_type, const char* biome_type, const char* preset,
                        const char* settings_preset, bool has_preset) {
        nbt::put_name(n, Tag::COMPOUND, dim_type);
        nbt::put_name(n, Tag::STRING, "type"); nbt::put_string(n, dim_type);
        nbt::put_name(n, Tag::COMPOUND, "generator");
        nbt::put_name(n, Tag::STRING, "type"); nbt::put_string(n, "minecraft:noise");
        nbt::put_name(n, Tag::COMPOUND, "biome_source");
        nbt::put_name(n, Tag::STRING, "type"); nbt::put_string(n, biome_type);
        if (has_preset) {
            nbt::put_name(n, Tag::STRING, "preset"); nbt::put_string(n, preset);
        }
        nbt::put_u8(n, Tag::END); // end biome_source
        nbt::put_name(n, Tag::STRING, "settings"); nbt::put_string(n, settings_preset);
        nbt::put_u8(n, Tag::END); // end generator
        nbt::put_u8(n, Tag::END); // end dimension
    };
    emit_dim("minecraft:the_nether", "minecraft:multi_noise", "minecraft:nether",  "minecraft:nether",  true);
    emit_dim("minecraft:the_end",    "minecraft:the_end",    "",                   "minecraft:end",     false);
    nbt::put_u8(n, Tag::END); // end dimensions
    nbt::put_u8(n, Tag::END); // end WorldGenSettings
    nbt::put_u8(n, Tag::END); // end Data
    nbt::put_u8(n, Tag::END); // end root

    nbt::gzip(n, gz_out);
}

} // namespace

namespace {
using ChunkSections = std::map<std::pair<int,int>, std::unordered_map<int, std::vector<int>>>;

// Add a placed voxel grid's cells into the shared chunk/section buckets.
// worldX = origin_x + x, worldZ = origin_z + z, worldY = base_y + y.
void add_grid(ChunkSections& cs, const VoxelGrid& g, int originX, int originZ, int baseY) {
    const int nx = g.nx, ny = g.ny, nz = g.nz;
    for (int x = 0; x < nx; ++x)
        for (int z = 0; z < nz; ++z)
            for (int y = 0; y < ny; ++y) {
                uint8_t s = g.grid[(size_t)x * ny * nz + (size_t)y * g.nz + z];
                if (s == 0) continue;
                int wx = originX + x, wz = originZ + z, wy = baseY + y;
                int ccx = wx >> 4, ccz = wz >> 4;
                int sy = wy >> 4;
                int ry = wy & 15, rz = wz & 15, rx = wx & 15;
                int cell = ry * 256 + rz * 16 + rx;
                auto& sec = cs[{ccx, ccz}][sy];
                if (sec.empty()) sec.assign(4096, 0);   // air default
                sec[cell] = (int)s;
            }
}

// Place a floor of minecraft:stone under the gallery strip.
// bb is min/max world x/z (inclusive); floorY is the Y level the floor sits at.
void add_floor(ChunkSections& cs, int minX, int maxX, int minZ, int maxZ, int floorY) {
    for (int wx = minX; wx <= maxX; ++wx)
        for (int wz = minZ; wz <= maxZ; ++wz) {
            int ccx = wx >> 4, ccz = wz >> 4;
            int sy = floorY >> 4;
            int ry = floorY & 15, rz = wz & 15, rx = wx & 15;
            int cell = ry * 256 + rz * 16 + rx;
            auto& sec = cs[{ccx, ccz}][sy];
            if (sec.empty()) sec.assign(4096, 0);
            sec[cell] = da::VOXEL_FILL_IDX + 1;
        }
}

// Serialize all collected chunks into one region file (region 0,0) and write
// the world directory + level.dat. Spawn set near (spawnX, spawnZ).
bool write_world_dir(const std::string& out_dir, const ChunkSections& chunkSections,
                     int spawnX, int spawnY, int spawnZ, const WorldOptions& opt) {
    if (chunkSections.empty()) return false;

    // Per-chunk WORLD_SURFACE heightmap, then serialize.
    std::map<std::pair<int,int>, std::vector<uint8_t>> chunkNbt;
    for (const auto& kv : chunkSections) {
        int ccx = kv.first.first, ccz = kv.first.second;
        std::vector<int> heightSurface(256, -1);
        for (const auto& sec_kv : kv.second) {
            int sy = sec_kv.first;
            const auto& cells = sec_kv.second;
            if (cells.empty()) continue;
            int worldYBase = sy * 16;
            for (int rx = 0; rx < 16; ++rx)
                for (int rz = 0; rz < 16; ++rz) {
                    int bestLocal = -1;
                    for (int ry = 15; ry >= 0; --ry)
                        if (cells[ry * 256 + rz * 16 + rx] != 0) { bestLocal = ry; break; }
                    if (bestLocal >= 0) {
                        int h = worldYBase + bestLocal;
                        int col = rz * 16 + rx;
                        if (h > heightSurface[col]) heightSurface[col] = h;
                    }
                }
        }
        std::vector<int> hs(256);
        for (int i = 0; i < 256; ++i) hs[i] = heightSurface[i] < 0 ? 0 : std::min(383, heightSurface[i] + 1);
        std::vector<uint8_t> nbt;
        serialize_chunk(nbt, ccx, ccz, kv.second, hs, opt.data_version);
        chunkNbt[{ccx, ccz}] = std::move(nbt);
    }

    // Group chunks by region (32x32 chunks each) and write one .mca per
    // region. Local chunk coords within a region are (cx & 31, cz & 31).
    // map: (regionRX, regionRZ) -> (localCX, localCZ) -> nbt
    std::map<std::pair<int,int>, std::map<std::pair<int,int>, std::vector<uint8_t>>> byRegion;
    for (auto& kv : chunkNbt) {
        int cx = kv.first.first, cz = kv.first.second;
        int rx = cx >> 5, rz = cz >> 5;            // region coords
        int lcx = cx & 31, lcz = cz & 31;
        byRegion[{rx, rz}][{lcx, lcz}] = std::move(kv.second);
    }

    if (!make_dirs(out_dir)) return false;
    std::string region_dir = out_dir + "/region";
    if (!make_dirs(region_dir)) return false;
    for (auto& kv : byRegion) {
        int rx = kv.first.first, rz = kv.first.second;
        char path[512];
        std::snprintf(path, sizeof(path), "%s/r.%d.%d.mca", region_dir.c_str(), rx, rz);
        if (!write_region(path, kv.second)) return false;
    }

    std::vector<uint8_t> levelGz;
    serialize_level_dat(levelGz, opt, spawnX, spawnY, spawnZ);
    {
        std::ofstream f(out_dir + "/level.dat", std::ios::binary);
        if (!f) return false;
        f.write((const char*)levelGz.data(), (std::streamsize)levelGz.size());
        if (!f.good()) return false;
    }
    {
        std::ofstream f(out_dir + "/level.dat_old", std::ios::binary);
        f.write((const char*)levelGz.data(), (std::streamsize)levelGz.size());
    }
    {
        std::ofstream f(out_dir + "/session.lock", std::ios::binary);
        uint8_t zero[8] = {0,0,0,0,0,0,0,0};
        f.write((const char*)zero, 8);
    }
    return true;
}
} // namespace

bool write_world(const std::string& out_dir,
                 const std::vector<float>& depth,
                 const std::vector<float>& conf,
                 const std::vector<std::array<float, 9>>& K,
                 const std::vector<std::array<float, 16>>& ext,
                 const std::vector<const uint8_t*>& images_u8,
                 int H, int W, int N, const WorldOptions& opt) {
    VoxelizeOptions vopt;
    vopt.size = opt.size;
    vopt.conf_thresh = opt.conf_thresh;
    vopt.conf_thresh_percentile = opt.conf_thresh_percentile;
    vopt.ensure_thresh_percentile = opt.ensure_thresh_percentile;
    vopt.base_fill = opt.base_fill;
    vopt.max_axis = opt.max_axis;
    VoxelGrid g = voxelize(depth, conf, K, ext, images_u8, H, W, N, vopt);
    if (g.nx == 0) return false;
    const int nx = g.nx, ny = g.ny, nz = g.nz;

    // Single sculpture: base at base_y, centered with a margin so chunks fall in
    // region (0,0) (chunk coords 0..31).
    int margin = 32;
    int originX = margin, originZ = margin;
    int baseY = opt.base_y;

    ChunkSections chunkSections;
    add_grid(chunkSections, g, originX, originZ, baseY);
    if (chunkSections.empty()) return false;

    int spawnX = originX + nx / 2;
    int spawnZ = originZ + nz / 2 + nz / 2 + 4;   // in front of the sculpture (+Z)
    int spawnY = baseY + ny + 2;
    return write_world_dir(out_dir, chunkSections, spawnX, spawnY, spawnZ, opt);
}

bool write_world_multi(const std::string& out_dir,
                       const std::vector<PlacedGrid>& grids,
                       const WorldOptions& opt) {
    if (grids.empty()) return false;
    ChunkSections chunkSections;
    int firstOriginX = 0, firstOriginZ = 0, firstNx = 0, firstNz = 0, firstNy = 0, firstBaseY = opt.base_y;
    bool any = false;
    for (const auto& pg : grids) {
        if (pg.grid.nx == 0) continue;
        add_grid(chunkSections, pg.grid, pg.origin_x, pg.origin_z, pg.base_y);
        any = true;
        if (firstNx == 0) {
            firstOriginX = pg.origin_x; firstOriginZ = pg.origin_z;
            firstNx = pg.grid.nx; firstNz = pg.grid.nz; firstNy = pg.grid.ny;
            firstBaseY = pg.base_y;
        }
    }
    if (!any) return false;

    // Build a stone floor under the frames so the player has solid ground.
    // Span the union of all frame X/Z extents.
    int lastFrameEndZ = firstOriginZ, maxX = firstOriginX + firstNx;
    int minX = firstOriginX;
    for (const auto& pg : grids)
        if (pg.grid.nx != 0) {
            lastFrameEndZ = std::max(lastFrameEndZ, pg.origin_z + pg.grid.nz);
            minX = std::min(minX, pg.origin_x);
            maxX = std::max(maxX, pg.origin_x + pg.grid.nx);
        }
    int floorY = firstBaseY - 1;
    int floorMinX = minX - 2;
    int floorMaxX = maxX + 1;
    int floorMinZ = firstOriginZ - opt.gallery_gap;
    int floorMaxZ = lastFrameEndZ + opt.gallery_gap;
    add_floor(chunkSections, floorMinX, floorMaxX, floorMinZ, floorMaxZ, floorY);

    // Spawn in front of the first frame (positive Z), on the floor, facing it.
    int spawnX = firstOriginX + firstNx / 2;
    int spawnZ = firstOriginZ - 4;
    int spawnY = firstBaseY;
    return write_world_dir(out_dir, chunkSections, spawnX, spawnY, spawnZ, opt);
}

} // namespace da
