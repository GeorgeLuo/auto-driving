#include "lab/desktop/feedback_image.hpp"
#include "lab/files.hpp"
#include <zlib.h>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;

ImageSize dimensions(std::uint32_t w, std::uint32_t h) {
    if (!w || !h || w > 8192 || h > 8192 || w*h > 20000000)
        throw std::invalid_argument("Invalid feedback image dimensions");
    return {int(w),int(h)};
}

ImageSize drawable(SDL_Renderer* renderer) {
    int w, h;
    if (SDL_GetRendererOutputSize(renderer,&w,&h) < 0) throw std::runtime_error(SDL_GetError());
    return dimensions(w,h);
}

// One IHDR, one IDAT and an empty IEND. Chunk lengths exclude their
// 4-byte length, 4-byte type and 4-byte CRC. All integers are big endian.
constexpr unsigned char signature[]{137,80,78,71,13,10,26,10};
constexpr unsigned char rgb8[]{8,2,0,0,0}; // RGB, deflate, standard filters, no interlace
constexpr std::size_t ihdr = sizeof signature, idat = ihdr+12+13, overhead = idat+12+12;

void put32(unsigned char* p, std::uint32_t value) {
    for (int i=3;i>=0;--i) {
        p[i] = static_cast<unsigned char>(value);
        value >>= 8;
    }
}

std::uint32_t get32(const unsigned char* p) {
    std::uint32_t value = 0;
    for (int i=0;i<4;++i) value = (value<<8) | p[i];
    return value;
}

void seal(unsigned char* chunk, const char* type, std::size_t length) {
    put32(chunk,length);
    std::memcpy(chunk+4,type,4);
    put32(chunk+8+length,crc32(0,chunk+4,4+length));
}

void validate(const unsigned char* chunk, const char* type, std::size_t length) {
    if (get32(chunk) != length || std::memcmp(chunk+4,type,4) ||
        get32(chunk+8+length) != crc32(0,chunk+4,4+length))
        throw std::invalid_argument("Unexpected or corrupt feedback PNG chunk");
}
}

DecodedImage feedback_pixels(SDL_Renderer* renderer) {
    if (!renderer || SDL_GetRenderTarget(renderer))
        throw std::invalid_argument("Feedback requires the window back buffer");
    auto size = drawable(renderer);
    SDL_Rect area{0,0,size.width,size.height};
    DecodedImage image{size,Bytes(size.width*size.height*3)};

    // SDL 2 clips readback to the viewport. Save it at unit scale to avoid
    // rounding the letterbox offsets through logical coordinates. Keep the
    // logical size and input mapping installed throughout, even on failure.
    SDL_Rect logical;
    SDL_RenderGetViewport(renderer,&logical);
    float sx, sy;
    SDL_RenderGetScale(renderer,&sx,&sy);
    if (SDL_RenderSetScale(renderer,1,1) < 0) throw std::runtime_error(SDL_GetError());
    SDL_Rect viewport;
    SDL_RenderGetViewport(renderer,&viewport);
    int result = SDL_RenderSetViewport(renderer,nullptr);
    if (!result)
        result = SDL_RenderReadPixels(renderer,&area,SDL_PIXELFORMAT_RGB24,image.rgb.data(),size.width*3);
    int restore = SDL_RenderSetViewport(renderer,&viewport);
    int scale = SDL_RenderSetScale(renderer,sx,sy);
    // A custom viewport set in logical units can have fractional pixel
    // offsets. When the physical round trip lost them, restore in those units.
    SDL_Rect current;
    SDL_RenderGetViewport(renderer,&current);
    if (!SDL_RectEquals(&current,&logical)) restore = SDL_RenderSetViewport(renderer,&logical);
    if (result < 0 || restore < 0 || scale < 0) throw std::runtime_error(SDL_GetError());
    auto after = drawable(renderer);
    if (after.width != size.width || after.height != size.height)
        throw std::runtime_error("Drawable resized during feedback capture");
    return image;
}

void write_feedback_png(const fs::path& file, const DecodedImage& image) {
    const auto [w,h] = dimensions(image.size.width,image.size.height);
    const std::size_t pitch = w*3;
    if (image.rgb.size() != pitch*h) throw std::invalid_argument("Expected packed feedback RGB");
    auto status = fs::symlink_status(file);
    if (fs::exists(status) && !fs::is_regular_file(status))
        throw std::invalid_argument("Expected a regular feedback image file");

    Bytes rows((pitch+1)*h);
    for (int y=0;y<h;++y) // zero filter byte before each scanline
        std::memcpy(rows.data()+y*(pitch+1)+1,image.rgb.data()+y*pitch,pitch);

    uLongf length = compressBound(rows.size());
    Bytes png(overhead+length);
    auto* p = png.data();
    std::memcpy(p,signature,ihdr);
    put32(p+ihdr+8,w);
    put32(p+ihdr+12,h);
    std::memcpy(p+ihdr+16,rgb8,sizeof rgb8);
    seal(p+ihdr,"IHDR",13);
    if (compress2(p+idat+8,&length,rows.data(),rows.size(),Z_BEST_SPEED) != Z_OK)
        throw std::runtime_error("Feedback PNG compression failed");
    seal(p+idat,"IDAT",length);
    seal(p+idat+12+length,"IEND",0);
    png.resize(overhead+length);
    write_recording_file(file,png);
}

DecodedImage read_feedback_png(const fs::path& file) {
    auto png = read_recording_file<Bytes>(file,64*1024*1024);
    const auto* p = png.data();
    if (png.size() <= overhead || std::memcmp(p,signature,ihdr) ||
        std::memcmp(p+ihdr+16,rgb8,sizeof rgb8))
        throw std::invalid_argument("Expected an RGB8 feedback PNG");

    // Derive the only variable chunk's extent from the bounded file size.
    // Never allocate or advance by an unchecked length from the recording.
    const std::size_t length = png.size()-overhead;
    validate(p+ihdr,"IHDR",13);
    const auto size = dimensions(get32(p+ihdr+8),get32(p+ihdr+12));
    validate(p+idat,"IDAT",length);
    validate(p+idat+12+length,"IEND",0);

    const std::size_t pitch = size.width*3;
    Bytes rows((pitch+1)*size.height);
    uLongf written = rows.size();
    uLong consumed = length;
    if (uncompress2(rows.data(),&written,p+idat+8,&consumed) != Z_OK ||
        written != rows.size() || consumed != length)
        throw std::invalid_argument("Invalid feedback PNG data stream");
    for (int y=0;y<size.height;++y) {
        const auto* row = rows.data()+y*(pitch+1);
        if (row[0]) throw std::invalid_argument("Unexpected feedback PNG filter");
        std::memmove(rows.data()+y*pitch,row+1,pitch);
    }
    rows.resize(pitch*size.height);
    return {size,std::move(rows)};
}
}
