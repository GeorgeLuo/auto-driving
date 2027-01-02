#include "lab/images.hpp"
#include <cstdio>
#include <jpeglib.h>
#include <memory>
#include <setjmp.h>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
struct Decoder {
    jpeg_decompress_struct jpeg{};
    jpeg_error_mgr error{};
    jmp_buf failure;
    DecodedImage frame;
    ~Decoder() { jpeg_destroy_decompress(&jpeg); }
};

DecodedImage read_frame(const std::vector<unsigned char>& bytes, const ImageSize* expected) {
    if (bytes.empty() || bytes.size() > 8*1024*1024) throw std::invalid_argument("Invalid JPEG size");
    // Keep all changed state on the heap across libjpeg's error jump.
    auto state = std::make_unique<Decoder>();
    auto& jpeg = state->jpeg;
    jpeg.err = jpeg_std_error(&state->error);
    jpeg.client_data = state.get();
    jpeg.err->error_exit = [](j_common_ptr p) { longjmp(static_cast<Decoder*>(p->client_data)->failure,1); };
    jpeg.err->emit_message = [](j_common_ptr p, int level) {
        if (level < 0) p->err->error_exit(p);
    };
    if (setjmp(state->failure)) throw std::invalid_argument("Corrupt JPEG");
    jpeg_create_decompress(&jpeg);
    jpeg_mem_src(&jpeg,bytes.data(),bytes.size());
    if (jpeg_read_header(&jpeg,TRUE) != JPEG_HEADER_OK || jpeg.num_components != 3 ||
        jpeg.image_width > 4096 || jpeg.image_height > 4096 || jpeg_has_multiple_scans(&jpeg))
        throw std::invalid_argument("Expected a single-scan color JPEG up to 4096 pixels per side");
    auto& frame = state->frame;
    frame.size = {int(jpeg.image_width),int(jpeg.image_height)};
    if (expected && (frame.size.width != expected->width || frame.size.height != expected->height))
        throw std::invalid_argument("Unexpected JPEG dimensions");
    frame.rgb.resize(frame.size.width*frame.size.height*3);
    jpeg.out_color_space = JCS_RGB;
    jpeg_start_decompress(&jpeg);
    while (jpeg.output_scanline < jpeg.output_height) {
        auto* row = frame.rgb.data()+jpeg.output_scanline*frame.size.width*3;
        if (jpeg_read_scanlines(&jpeg,&row,1) != 1) throw std::invalid_argument("Incomplete JPEG");
    }
    if (!jpeg_finish_decompress(&jpeg) || jpeg.src->bytes_in_buffer)
        throw std::invalid_argument("Unexpected JPEG trailer");
    return std::move(frame);
}
}

DecodedImage read_jpeg(const std::vector<unsigned char>& bytes) {
    return read_frame(bytes,nullptr);
}

std::vector<unsigned char> decode_jpeg(const std::vector<unsigned char>& bytes, ImageSize expected) {
    return read_frame(bytes,&expected).rgb;
}
}
