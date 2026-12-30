#include "lab/desktop/feedback_image.hpp"
#include "lab/files.hpp"
#include <zlib.h>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
using namespace sim::lab;
using Bytes = std::vector<unsigned char>;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void sdl(int code) {
    if (code < 0) throw std::runtime_error(SDL_GetError());
}

template<class F>
void rejects(F run, const char* message) {
    try { run(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error(message);
}

struct Temporary {
    fs::path root = fs::temp_directory_path()/("feedback-image-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Temporary() { check(fs::create_directory(root),"Cannot create scratch directory"); }
    ~Temporary() {
        std::error_code ignored;
        fs::remove_all(root,ignored);
    }
};

void round_trip(const fs::path& file, const DecodedImage& original) {
    write_feedback_png(file,original);
    auto decoded = read_feedback_png(file);
    check(decoded.size.width == original.size.width && decoded.size.height == original.size.height &&
          decoded.rgb == original.rgb,"PNG changed the captured pixels");
}

void capture(const fs::path& file, int w, int h, bool custom = false) {
    std::unique_ptr<SDL_Surface,decltype(&SDL_FreeSurface)> screen(
        SDL_CreateRGBSurfaceWithFormat(0,w,h,32,SDL_PIXELFORMAT_RGBA32),SDL_FreeSurface);
    check(bool(screen),"Cannot allocate software surface");
    std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> owner(
        SDL_CreateSoftwareRenderer(screen.get()),SDL_DestroyRenderer);
    auto* r = owner.get();
    check(r,"Cannot create software renderer");
    std::unique_ptr<SDL_Texture,decltype(&SDL_DestroyTexture)> ink(
        SDL_CreateTexture(r,SDL_PIXELFORMAT_RGBA32,SDL_TEXTUREACCESS_TARGET,1,1),SDL_DestroyTexture);
    check(bool(ink),"Cannot allocate ink texture");
    sdl(SDL_SetRenderTarget(r,ink.get()));
    sdl(SDL_SetRenderDrawColor(r,255,255,255,255));
    sdl(SDL_RenderClear(r));
    rejects([&]{ feedback_pixels(r); },"Read an offscreen texture as a window");
    check(SDL_GetRenderTarget(r) == ink.get(),"Readback changed render target");
    sdl(SDL_SetRenderTarget(r,nullptr));
    sdl(SDL_RenderSetLogicalSize(r,1280,800));
    SDL_Rect area{43,77,1019,610};
    if (custom) sdl(SDL_RenderSetViewport(r,&area));
    sdl(SDL_SetRenderDrawColor(r,9,18,27,255));
    sdl(SDL_RenderClear(r));
    sdl(SDL_SetRenderDrawColor(r,41,52,63,255));
    sdl(SDL_RenderFillRect(r,nullptr));
    SDL_Rect clip{34,47,600,250}, stamp{500,100,180,140}, viewport, saved_clip;
    sdl(SDL_RenderSetClipRect(r,&clip));
    SDL_RenderGetViewport(r,&viewport);
    SDL_RenderGetClipRect(r,&saved_clip);
    float sx, sy;
    SDL_RenderGetScale(r,&sx,&sy);

    auto paint = [&](Uint8 red) {
        sdl(SDL_SetTextureColorMod(ink.get(),red,105,216));
        sdl(SDL_RenderCopy(r,ink.get(),nullptr,&stamp));
        auto image = feedback_pixels(r);
        int lw, lh;
        float x, y;
        SDL_Rect view, current_clip;
        SDL_RenderGetLogicalSize(r,&lw,&lh);
        SDL_RenderGetScale(r,&x,&y);
        SDL_RenderGetViewport(r,&view);
        SDL_RenderGetClipRect(r,&current_clip);
        check(lw == 1280 && lh == 800 && x == sx && y == sy &&
              SDL_RectEquals(&viewport,&view) && SDL_RectEquals(&saved_clip,&current_clip),
              "Readback changed logical coordinates or clipping");
        check(image.size.width == w && image.size.height == h && image.rgb.size() == std::size_t(w*h*3),
              "Readback must include the entire drawable");
        for (int row=0;row<h;++row) {
            auto* src = static_cast<const Uint8*>(screen->pixels)+row*screen->pitch;
            for (int col=0;col<w;++col)
                check(!std::memcmp(src+4*col,image.rgb.data()+3*(row*w+col),3),
                      "Readback differs from the software surface");
        }
        return image;
    };

    auto clean = paint(143);
    auto marked = paint(227);
    int changed = 0, bars = 0;
    for (std::size_t i=0;i<clean.rgb.size();i+=3) {
        changed += clean.rgb[i] == 143;
        bars += clean.rgb[i] == 9;
        check(marked.rgb[i] == (clean.rgb[i] == 143 ? 227 : clean.rgb[i]),"Ink shifted after readback");
    }
    check(changed > 0 && (w*800 == h*1280 || bars > 0),"Missing ink or letterbox");
    round_trip(file,marked);
}

void malformed(const fs::path& root) {
    auto file = root/"test.png";
    DecodedImage tiny{{1,1},{0,128,255}};
    round_trip(file,tiny);
    const auto valid = read_recording_file<Bytes>(file,256);
    auto invalid = [&](const Bytes& png) {
        write_recording_file(file,png);
        rejects([&]{ read_feedback_png(file); },"Accepted invalid PNG");
    };
    invalid({});
    invalid({137,80,78,71});
    for (unsigned offset : {0,16,25,29,33,37,41}) {
        auto png = valid;
        png[offset] ^= 1;
        invalid(png);
    }
    auto png = valid;
    png.pop_back();
    invalid(png);
    png = valid;
    png.push_back(0);
    invalid(png);

    // Valid chunk CRCs must not allow bogus dimensions or a bad deflate stream.
    auto put = [](unsigned char* dest, unsigned long n) {
        for (int i=3;i>=0;--i,n>>=8) dest[i] = static_cast<unsigned char>(n);
    };
    png = valid;
    put(png.data()+16,5000);
    put(png.data()+20,4001);
    put(png.data()+29,crc32(0,png.data()+12,17));
    invalid(png);
    // IDAT has a 41-byte prefix and a 16-byte suffix (CRC and IEND).
    auto bad_stream = [&](Bytes changed) {
        auto length = changed.size()-41-16;
        put(changed.data()+33,length);
        put(changed.data()+41+length,crc32(0,changed.data()+37,4+length));
        invalid(changed);
    };
    png = valid;
    png[41] ^= 1;
    bad_stream(png);
    png = valid;
    png.insert(png.end()-16,0); // even a valid stream must consume the entire IDAT
    bad_stream(png);

    fs::resize_file(file,64*1024*1024+1);
    rejects([&]{ read_feedback_png(file); },"Accepted oversized PNG file");
    rejects([&]{ read_feedback_png(root/"absent.png"); },"Accepted missing PNG");
    rejects([&]{ write_feedback_png(root/"missing"/"out.png",tiny); },"Ignored file write failure");
    rejects([&]{ write_feedback_png(file,{{8193,1},Bytes(8193*3)}); },"Accepted excessive width");
    rejects([&]{ write_feedback_png(file,{{1,0},{}}); },"Accepted zero height");
    rejects([&]{ write_feedback_png(file,{{1,1},{1,2}}); },"Accepted incomplete RGB");
    rejects([&]{ feedback_pixels(nullptr); },"Accepted null renderer");
}
}

int main() {
    try {
        Temporary tmp;
        sdl(SDL_Init(0));
        auto file = tmp.root/"annotated image.png";
        capture(file,1280,800);
        capture(file,1003,827);
        capture(file,1801,827);
        capture(file,1201,700,true);
        capture(file,2560,1600);
        malformed(tmp.root);
        SDL_Quit();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        SDL_Quit();
        return 1;
    }
}
