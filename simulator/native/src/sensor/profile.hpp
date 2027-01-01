#pragma once
#include "core/json.hpp"
#include <cstdint>

namespace sim {
enum class Device { native, pi4, pi4_busy };
// How scene light becomes an image. Independent of size, timing and lens.
enum class Rendering { standard, picar };
struct CameraMode { const char* name; int width, height; };
inline constexpr CameraMode camera_modes[] = {
    {"qqvga",160,120}, {"qvga",320,240}, {"wide",640,360}, {"vga",640,480}
};
struct ImageRequest {
    static constexpr int min_width = 80, max_width = 640, min_height = 60, max_height = 480;
    static constexpr double min_quality = .4, max_quality = .9;

    int width = max_width, height = max_height;
    double quality = .8;
    Device device = Device::native;
    Rendering rendering = Rendering::standard;

    bool valid() const {
        return width >= min_width && width <= max_width && height >= min_height && height <= max_height &&
               quality >= min_quality && quality <= max_quality;
    }
};
ImageRequest image_request(const Json& options, ImageRequest defaults = {});
const char* device_name(Device device);
const char* rendering_name(Rendering rendering);
Rendering read_rendering(const std::string& name);

// Conservative, single-buffer camera path. A source exposure can start on
// a rate slot only after the previous frame has left the modeled device.
struct CameraBudget {
    static constexpr int min_hz = 1, max_hz = 30;
    ImageRequest image;
    double requested_hz;
    uint64_t period_us, slots = 1;
    uint64_t readout_us = 0, copy_us = 0, encode_us = 0, wire_us = 0;
    uint64_t bytes_on_wire = 0, buffer_bytes = 0, memory_bytes = 0;
    unsigned clock_mhz = 0, bandwidth_mb_s = 0, link_mbit_s = 0;
    double other_cores = 0;
    uint64_t latency_us() const { return readout_us+copy_us+encode_us+wire_us; }
    Json report() const;
};
CameraBudget camera_budget(ImageRequest image, double rate_hz);
}
