#pragma once
// Minimal, dependency-free NBT + gzip/zlib stream writers used by the
// minecraft_export (.nbt structure, gzip-wrapped) and world_export (level.dat
// gzip-wrapped; region chunks zlib-wrapped) exporters. Big-endian on disk, as
// the NBT format requires. Compression uses RFC 1951 *stored* (uncompressed)
// deflate blocks — valid deflate that any decoder accepts, at the cost of no
// size reduction. This keeps the whole project dependency-free (no zlib),
// matching the glb/COLMAP/PLY writers' ethos.
#include <cstdint>
#include <cstring>
#include <vector>

namespace da { namespace nbt {

// Tag type IDs.
enum Tag : uint8_t {
    END = 0, BYTE = 1, SHORT = 2, INT = 3, LONG = 4, FLOAT = 5, DOUBLE = 6,
    BYTE_ARRAY = 7, STRING = 8, LIST = 9, COMPOUND = 10, INT_ARRAY = 11, LONG_ARRAY = 12,
};

// Append helpers (big-endian) to a raw byte buffer.
inline void put_u8 (std::vector<uint8_t>& b, uint8_t  v){ b.push_back(v); }
inline void put_i8 (std::vector<uint8_t>& b, int8_t   v){ b.push_back((uint8_t)v); }
inline void put_u16(std::vector<uint8_t>& b, uint16_t v){ b.push_back(v >> 8); b.push_back(v & 0xFF); }
inline void put_i16(std::vector<uint8_t>& b, int16_t  v){ put_u16(b, (uint16_t)v); }
inline void put_i32(std::vector<uint8_t>& b, int32_t  v){ uint32_t u=(uint32_t)v; b.push_back(u>>24); b.push_back((u>>16)&0xFF); b.push_back((u>>8)&0xFF); b.push_back(u&0xFF); }
inline void put_i64(std::vector<uint8_t>& b, int64_t  v){ uint64_t u=(uint64_t)v; for(int i=7;i>=0;--i) b.push_back((uint8_t)((u>>(8*i))&0xFF)); }
inline void put_f32(std::vector<uint8_t>& b, float    v){ uint32_t u; std::memcpy(&u,&v,4); for(int i=3;i>=0;--i) b.push_back((uint8_t)((u>>(8*i))&0xFF)); }
inline void put_f64(std::vector<uint8_t>& b, double   v){ uint64_t u; std::memcpy(&u,&v,8); for(int i=7;i>=0;--i) b.push_back((uint8_t)((u>>(8*i))&0xFF)); }
inline void put_string(std::vector<uint8_t>& b, const char* s){
    size_t n = std::strlen(s);
    put_u16(b, (uint16_t)n);
    for (size_t i = 0; i < n; ++i) b.push_back((uint8_t)s[i]);
}
// Write a named tag header: tag id + (2-byte length) name.
inline void put_name(std::vector<uint8_t>& b, uint8_t tag_id, const char* name){
    put_u8(b, tag_id); put_string(b, name);
}

// CRC32 (IEEE polynomial). Used by the gzip trailer.
inline uint32_t crc32(const uint8_t* p, size_t n){
    static uint32_t table[256]; static bool init=false;
    if(!init){ for(uint32_t i=0;i<256u;++i){ uint32_t c=i; for(int k=0;k<8;++k) c=(c&1)?(0xEDB88320u^(c>>1)):(c>>1); table[i]=c; } init=true; }
    uint32_t crc=0xFFFFFFFFu;
    for(size_t i=0;i<n;++i) crc=table[(crc^p[i])&0xFF]^(crc>>8);
    return crc^0xFFFFFFFFu;
}
// Adler-32. Used by the zlib trailer.
inline uint32_t adler32(const uint8_t* p, size_t n){
    uint32_t a=1, b=0; for(size_t i=0;i<n;++i){ a=(a+p[i])%65521u; b=(b+a)%65521u; } return (b<<16)|a;
}

// Append a sequence of RFC 1951 *stored* deflate blocks (one per 65535-byte
// chunk, BFINAL on the last) to `out`. Valid deflate; no compression.
inline void put_stored_deflate(std::vector<uint8_t>& out, const uint8_t* p, size_t n){
    size_t off=0;
    while (off < n || n==0) {
        size_t chunk = (n==0)?0:std::min((size_t)65535, n-off);
        uint8_t bfinal = (off + chunk >= n) ? 1 : 0;
        // Stored block: 1 byte header (BFINAL|BTYPE=00), 2-byte LEN, 2-byte NLEN,
        // then the raw bytes. (BTYPE is the low 2 bits of the header byte.)
        out.push_back(bfinal);
        out.push_back((uint8_t)(chunk & 0xFF)); out.push_back((uint8_t)((chunk>>8)&0xFF));
        uint16_t nlen=(uint16_t)(~chunk); out.push_back((uint8_t)(nlen&0xFF)); out.push_back((uint8_t)((nlen>>8)&0xFF));
        if (chunk) out.insert(out.end(), p+off, p+off+chunk);
        off += chunk;
        if (n==0) break; // single empty block
    }
}

// Wrap payload in a gzip (RFC 1952) stream (used by level.dat and .nbt).
inline void gzip(const std::vector<uint8_t>& payload, std::vector<uint8_t>& out){
    out.insert(out.end(), {0x1F,0x8B,0x08,0x00,0,0,0,0,0x00,0xFF}); // hdr
    put_stored_deflate(out, payload.data(), payload.size());
    uint32_t crc=crc32(payload.data(),payload.size());
    for(int i=0;i<4;++i) out.push_back((uint8_t)((crc>>(8*i))&0xFF));      // CRC32 LE
    uint32_t isz=(uint32_t)payload.size();
    for(int i=0;i<4;++i) out.push_back((uint8_t)((isz>>(8*i))&0xFF));      // ISIZE LE
}

// Wrap payload in a zlib (RFC 1950) stream (used by region .mca chunk data).
inline void zlib(const std::vector<uint8_t>& payload, std::vector<uint8_t>& out){
    out.push_back(0x78); out.push_back(0x01); // CMF=deflate/32K, FLG=level 1 (low)
    put_stored_deflate(out, payload.data(), payload.size());
    uint32_t ad=adler32(payload.data(),payload.size());
    for(int i=3;i>=0;--i) out.push_back((uint8_t)((ad>>(8*i))&0xFF)); // Adler32 BE
}

}} // namespace da::nbt
