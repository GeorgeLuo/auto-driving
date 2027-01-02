#include "scene/asset_loader.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include "sensor/jpeg.hpp"
#include <iostream>
#include <stdexcept>

namespace {
using namespace sim;
void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
void test(const World& world) {
    auto renderer = make_renderer("software");
    for (auto size : {ImageSize{2,1}, ImageSize{1,0}, ImageSize{-1,1}, ImageSize{1000000,1000000}}) {
        try { encode_jpeg({1,2,3},size,.8); }
        catch (const std::invalid_argument&) { continue; }
        throw std::runtime_error("Invalid RGB payload accepted");
    }
    auto bounds = usage().at("protocol").at("cameraStream").at("bounds");
    check(bounds == Json{{"width",{80,640}},{"height",{60,480}},{"maxRateHz",{1,30}}},"camera bounds");
    auto rounded = image_request({{"width",80.49},{"height",60.5},{"quality",.4}});
    check(rounded.width == 80 && rounded.height == 61 && camera_budget(rounded,1).period_us == 1000000,
          "numeric camera request compatibility");
    auto initial = image_request(Json::object());
    auto free = camera_budget(initial,30);
    check(initial.width == 640 && initial.height == 480 && initial.quality == .8 &&
          free.latency_us() == 0 && free.slots == 1 && !free.report().contains("estimate"),"defaults");
    struct Expected { uint64_t pi, busy, slots, busy_slots; };
    const Expected durations[] = {{10046,16413,1,1},{23281,46852,1,2},
                                  {58575,128021,2,4},{76222,168605,3,6}};
    for (size_t i=0;i<std::size(camera_modes);++i) {
        auto mode = camera_modes[i];
        auto normal = image_request({{"cameraMode",mode.name},{"device","pi4"}});
        auto busy = image_request({{"device","pi4-busy"}},normal);
        auto a = camera_budget(normal,30), b = camera_budget(busy,30);
        auto expected = durations[i];
        check(normal.width == mode.width && normal.height == mode.height &&
              a.latency_us() == expected.pi && b.latency_us() == expected.busy &&
              a.slots == expected.slots && b.slots == expected.busy_slots,"mode timing");
        check(a.report().at("classification") == "non-sensor" && a.buffer_bytes == b.buffer_bytes &&
              b.encode_us == a.encode_us*3 && a.slots*a.period_us >= a.latency_us(),"resource estimates");
        auto frame = stream_frame(world,*renderer,busy,"test",0);
        auto& image = frame.at("sensor").at("image");
        check(image.at("width") == mode.width && image.at("height") == mode.height &&
              frame.at("sensor").size() == 1 && !image.contains("device"),"image only");
        check(frame.at("sensor") == capture(world,*renderer,normal).at("sensor"),"time only, no pixel drift");
    }
    // Exercise lookup, replacement and eviction on a shared camera.
    CameraSampler mixed({.12,.1});
    for (int width : {160,200,160,320,160,200}) {
        LinearRgbImage image{{width,120},std::vector<double>(3*width*120,125.)};
        auto reference = CameraSampler({.12,.1}).apply(image);
        check(mixed.apply(image) == reference,"mixed-size sampling grid");
    }
    auto small = image_request({{"device","pi4"},{"quality",.4}});
    auto large = image_request({{"quality",.9}},small);
    check(camera_budget(large,5).slots == 1 &&
          camera_budget(small,30).wire_us < camera_budget(large,30).wire_us,"link sensitivity");
    for (auto request : {Json{{"cameraMode","hd"}}, Json{{"cameraMode","qvga"},{"width",320}},
                         Json{{"device","unrecognized"}},Json{{"width",640.1}},Json{{"height",59.9}},
                         Json{{"quality",.91}}}) {
        try { image_request(request); }
        catch (const std::invalid_argument&) { continue; }
        throw std::runtime_error("Invalid request accepted");
    }
}
}

int main(int, char** argv) {
    try {
        test(World(read_json(argv[1]),std::make_shared<const AssetCatalog>(load_asset_catalog(argv[2]))));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
