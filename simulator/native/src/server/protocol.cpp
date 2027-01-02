#include "server/protocol.hpp"
#include "sensor/jpeg.hpp"
#include <cmath>
#include <stdexcept>

namespace sim {
static std::string base64(const std::vector<unsigned char>& bytes) {
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output; output.reserve((bytes.size()+2)/3*4);
    for (size_t i=0;i<bytes.size();i+=3) {
        uint32_t value = uint32_t(bytes[i])<<16;
        if (i+1<bytes.size()) value |= uint32_t(bytes[i+1])<<8;
        if (i+2<bytes.size()) value |= bytes[i+2];
        output += alphabet[value>>18]; output += alphabet[(value>>12)&63];
        output += i+1<bytes.size() ? alphabet[(value>>6)&63] : '=';
        output += i+2<bytes.size() ? alphabet[value&63] : '=';
    }
    return output;
}
std::vector<unsigned char> render_rgb(const Renderer& renderer, const std::shared_ptr<const Map>& scene,
                                      const CameraPose& camera, ImageSize size, const CameraSampler& sampler) {
    return sampler.apply(renderer.render(scene,camera,size),size);
}
std::vector<unsigned char> render_rgb(const World& world, const Renderer& renderer, int width, int height) {
    if (width < 1 || height < 1 || width > ImageRequest::max_width || height > ImageRequest::max_height)
        throw std::invalid_argument("Invalid render dimensions");
    return render_rgb(renderer,world.configuration.map,world.camera_pose(),{width,height},
                      *world.configuration.camera_sampler);
}
std::vector<unsigned char> render_rgb(const World& world, const Renderer& renderer, const ImageRequest& request) {
    const ImageSize size{request.width,request.height};
    if (request.rendering == Rendering::standard) return render_rgb(world,renderer,size.width,size.height);
    if (size.width < 1 || size.height < 1 || size.width > ImageRequest::max_width || size.height > ImageRequest::max_height)
        throw std::invalid_argument("Invalid render dimensions");
    auto camera = world.camera_pose();
    camera.projection.set_rendering(request.rendering);
    const auto light = renderer.render(world.configuration.map,camera,size);
    if (light.size.width != size.width || light.size.height != size.height)
        throw std::runtime_error("Renderer returned unexpected image dimensions");
    return develop_picar(light,world.exposure());
}
std::vector<unsigned char> render_jpeg(const World& world, const Renderer& renderer, const ImageRequest& request) {
    return encode_jpeg(render_rgb(world,renderer,request),
                       {request.width,request.height},request.quality);
}
static Json sensor_image(const World& world, const Renderer& renderer, const ImageRequest& request) {
    auto bytes = render_jpeg(world,renderer,request);
    return {{"image",{{"contentType","image/jpeg"},{"rendererId",renderer.id()},
        {"width",request.width},{"height",request.height},{"dataUrl","data:image/jpeg;base64,"+base64(bytes)}}}};
}
static const Json preserved_fields = {"gameId","scenarioId","simulationEpoch","playback", "controlSource","controlInput","actorId","cameraId"};
Json message(const std::string& type, const Json& request, const Json& payload) {
    Json result = {{"type",type},{"payload",payload}};
    if (request.contains("request_id")) result["request_id"] = request["request_id"];
    return result;
}
Json capture(const World& world, const Renderer& renderer, const ImageRequest& request) {
    auto fingerprint = world.fingerprint();
    return {{"contractVersion",1},{"captureId",world.epoch+":"+std::to_string(world.frame)+":"+std::to_string(world.revision)},
        {"actorId","chaser"},{"frameIdentity",world.identity()},{"playback",{{"advanced",false}}},
        {"configurationRevision",world.revision},{"sensor",sensor_image(world,renderer,request)},
        {"evaluator",{{"classification","non-sensor"}}},
        {"passiveObservation",{{"supported",true},{"queryId","atomic-evaluation-capture"},
            {"actorId","chaser"},{"cameraId","front_camera"},{"preservedFields",preserved_fields},
            {"preservation",{{"preserved",true},{"before",fingerprint},{"after",fingerprint}}}}}};
}
Json stream_frame(const World& world, const Renderer& renderer, const ImageRequest& request, const std::string& subscription, uint64_t dropped) {
    auto source_time = monotonic_us();
    auto sensor = sensor_image(world,renderer,request);
    return {{"subscriptionId",subscription},{"actorId","chaser"},{"cameraId","front_camera"},
        {"frameIdentity",world.identity()},{"configurationRevision",world.revision},
        {"simulationTimeSeconds",world.simulation_time},{"appliedCommandSequence",world.applied_command_sequence},
        {"sourceTimestampUs",source_time},{"publishedAtUs",monotonic_us()},
        {"playback",{{"advanced",false}}},{"droppedFrameCount",dropped},{"sensor",std::move(sensor)}};
}
Json usage() {
    Json camera = {{"supported",true},
        {"actors",{"chaser"}},{"cameras",{"front_camera"}},{"imageFormat","image/jpeg"},
        {"dropPolicies",{"latest-frame"}},{"renderings",{"standard","picar","picar-v1"}},
        {"bounds",{{"width",{ImageRequest::min_width,ImageRequest::max_width}},
                   {"height",{ImageRequest::min_height,ImageRequest::max_height}},
                   {"maxRateHz",{CameraBudget::min_hz,CameraBudget::max_hz}}}}};
    return {{"gameId","chase"},{"backend","native"},{"protocol",{{"cameraStream",camera}}},
        {"commands",{"set-chaser-input","set-chaser-control-source","configure","load-map","reset","step"}},
        {"queries",{"atomic-evaluation-capture","native-state","camera-profile"}}};
}
Json command(World& world, const std::string& id, const Json& payload) {
    if (id == "set-chaser-input") {
        require_keys(payload,{"motion","forward","reverse","steering","throttle"});
        Input next;
        if (payload.contains("motion")) {
            auto motion = payload.at("motion").get<std::string>();
            if (motion != "none" && motion != "forward" && motion != "reverse") throw std::invalid_argument("Invalid motion");
            next.forward = motion == "forward"; next.reverse = motion == "reverse";
            if ((payload.contains("forward") && payload["forward"].get<bool>() != next.forward) ||
                (payload.contains("reverse") && payload["reverse"].get<bool>() != next.reverse))
                throw std::invalid_argument("motion and direction flags disagree");
        } else {
            next.forward = payload.value("forward",false); next.reverse = payload.value("reverse",false);
        }
        if (next.forward && next.reverse) throw std::invalid_argument("Conflicting directions");
        next.steering = payload.contains("steering") ? number(payload,"steering",-1,1) : 0;
        next.throttle = payload.contains("throttle") ? number(payload,"throttle",0,1) : 1;
        world.input = next;
        ++world.command_sequence;
        return {{"commandSequence",world.command_sequence},{"effectiveFrameIndex",world.frame+1}};
    }
    if (id == "set-chaser-control-source") {
        require_keys(payload,{"source"});
        if (payload.at("source") != "ws") throw std::invalid_argument("Native prototype supports only ws control");
        return {{"source","ws"}};
    }
    if (id == "configure") return world.configure(payload);
    if (id == "load-map" || id == "reset") {
        if (id == "load-map" && world.playing) throw std::invalid_argument("Pause before replacing the map");
        World replacement(id == "load-map" ? payload : world.configuration.document,world.assets);
        replacement.playing = world.playing;
        world = std::move(replacement);
        return world.identity();
    }
    if (id == "step") {
        require_keys(payload,{"frames"});
        if (world.playing) throw std::invalid_argument("Pause before explicit stepping");
        if (!payload.at("frames").is_number_integer()) throw std::invalid_argument("frames must be an integer");
        auto count = int(number(payload,"frames",1,20000));
        for (int i=0;i<count;++i) world.step();
        return world.identity();
    }
    throw std::invalid_argument("Unsupported command: " + id);
}
}
