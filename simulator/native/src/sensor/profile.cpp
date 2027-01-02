#include "sensor/profile.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace sim {
namespace {
struct DeviceName { Device device; const char* name; };
constexpr DeviceName devices[] = {
    {Device::native,"native"}, {Device::pi4,"pi4"}, {Device::pi4_busy,"pi4-busy"}
};
}

const char* device_name(Device device) {
    for (const auto& entry : devices)
        if (device == entry.device) return entry.name;
    return devices[0].name;
}

const char* rendering_name(Rendering rendering) {
    if (rendering == Rendering::picar_v1) return "picar-v1";
    return rendering == Rendering::picar ? "picar" : "standard";
}

Rendering read_rendering(const std::string& name) {
    for (auto rendering : {Rendering::standard,Rendering::picar,Rendering::picar_v1})
        if (name == rendering_name(rendering)) return rendering;
    throw std::invalid_argument("Expected standard, picar or picar-v1 camera rendering");
}

ImageRequest image_request(const Json& options, ImageRequest request) {
    if (!options.is_object()) throw std::invalid_argument("Image options must be an object");
    if (options.value("actorId",std::string("chaser")) != "chaser" ||
        options.value("cameraId",std::string("front_camera")) != "front_camera")
        throw std::invalid_argument("Only chaser/front_camera is supported");
    if (options.value("imageFormat",std::string("image/jpeg")) != "image/jpeg")
        throw std::invalid_argument("Only image/jpeg is supported");
    if (options.contains("cameraMode")) {
        if (options.contains("width") || options.contains("height"))
            throw std::invalid_argument("Specify cameraMode or explicit dimensions");
        const auto& name = options.at("cameraMode");
        auto mode = std::find_if(std::begin(camera_modes),std::end(camera_modes),
                                 [&](CameraMode m){ return name == m.name; });
        if (mode == std::end(camera_modes)) throw std::invalid_argument("Unknown cameraMode");
        request.width = mode->width;
        request.height = mode->height;
    }
    if (options.contains("width"))
        request.width = int(std::round(number(options,"width",ImageRequest::min_width,ImageRequest::max_width)));
    if (options.contains("height"))
        request.height = int(std::round(number(options,"height",ImageRequest::min_height,ImageRequest::max_height)));
    if (options.contains("quality"))
        request.quality = number(options,"quality",ImageRequest::min_quality,ImageRequest::max_quality);
    if (options.contains("rendering")) request.rendering = read_rendering(options.at("rendering").get<std::string>());
    if (options.contains("device")) {
        auto name = options.at("device").get<std::string>();
        auto entry = std::find_if(std::begin(devices),std::end(devices),
                                  [&](DeviceName item){ return name == item.name; });
        if (entry == std::end(devices)) throw std::invalid_argument("Unknown camera device");
        request.device = entry->device;
    }
    return request;
}

CameraBudget camera_budget(ImageRequest image, double rate_hz) {
    if (!(rate_hz >= CameraBudget::min_hz && rate_hz <= CameraBudget::max_hz) || !image.valid())
        throw std::invalid_argument("Invalid camera budget");
    CameraBudget budget{image,rate_hz,uint64_t(std::llround(1e6/rate_hz))};
    if (image.device == Device::native) return budget;

    // Scenario assumptions, not board measurements. The JPEG stage uses at
    // most one of four cores. Account for contention, clock and link sharing
    // separately so a busy profile affects small and large images differently.
    bool busy = image.device == Device::pi4_busy;
    budget.clock_mhz = busy ? 1000 : 1500;
    budget.other_cores = busy ? 3.5 : 2;
    budget.bandwidth_mb_s = busy ? 600 : 1200;
    budget.link_mbit_s = busy ? 10 : 20;
    double cycles_per_us = budget.clock_mhz*std::min(1.,4-budget.other_cores);
    uint64_t pixels = uint64_t(image.width)*image.height;
    uint64_t jpeg = 700+(pixels*3*uint64_t(std::llround(image.quality*100))+999)/1000;
    budget.bytes_on_wire = 640+4*((jpeg+2)/3);
    budget.buffer_bytes = 6*pixels+jpeg+budget.bytes_on_wire;
    budget.memory_bytes = 12*pixels+2*jpeg+budget.bytes_on_wire;
    budget.readout_us = 5000+(pixels+89)/90;
    budget.copy_us = (budget.memory_bytes+budget.bandwidth_mb_s-1)/budget.bandwidth_mb_s;
    budget.encode_us = uint64_t(std::ceil(120*pixels/cycles_per_us));
    budget.wire_us = (8*budget.bytes_on_wire+budget.link_mbit_s-1)/budget.link_mbit_s;
    budget.slots = (budget.latency_us()+budget.period_us-1)/budget.period_us;
    return budget;
}

Json CameraBudget::report() const {
    Json result = {{"classification","non-sensor"},{"device",device_name(image.device)},
        {"width",image.width},{"height",image.height},{"quality",image.quality},
        {"requestedHz",requested_hz},{"periodUs",period_us},{"slots",slots},
        {"scheduledHz",requested_hz/slots},{"modelLatencyUs",latency_us()}};
    if (photographic(image.rendering)) result["rendering"] = rendering_name(image.rendering);
    if (image.rendering == Rendering::picar) result["surfaceVersion"] = 2;
    if (image.device != Device::native) {
        result["estimate"] = {{"cores",4},{"otherCoreEquivalents",other_cores},{"clockMHz",clock_mhz},
            {"memoryMBps",bandwidth_mb_s},{"linkMbps",link_mbit_s},{"readoutUs",readout_us},
            {"copyUs",copy_us},{"encodeUs",encode_us},{"transmitUs",wire_us},
            {"bufferBytes",buffer_bytes},{"memoryTrafficBytes",memory_bytes},{"bytesOnWire",bytes_on_wire}};
    }
    return result;
}
}
