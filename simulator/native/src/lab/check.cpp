#include "lab/check.hpp"
#include "lab/files.hpp"
#include "lab/images.hpp"
#include "lab/layout.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
constexpr double probe_seconds = 3; // of full throttle, after any motor lag

double rounded(double value, double steps = 1e4) { return std::round(value*steps)/steps; }
std::string decimal(double value) { return Json(rounded(value,1000)).dump(); }

std::string in_the_way(const PoseConflict& conflict) {
    if (!conflict.obstacle) return "the edge of the map";
    return conflict.obstacle->empty() ? "an unnamed obstacle" : *conflict.obstacle;
}

// Full throttle straight ahead or back from spawn, for at most one car length.
struct Probe {
    double length, distance = 0;
    std::size_t steps = 0;
    bool contact = false; // a loose prop can be touched and still leave the way clear
    std::optional<double> moved_at{};       // simulated time at the end of the first step with motion
    std::optional<std::string> obstacle{};  // what stopped the car

    bool clear() const { return distance+1e-10 >= length; }
    std::string describe() const {
        if (clear()) return "is clear for one car length";
        if (obstacle) return "is blocked by "+*obstacle+" after "+decimal(distance)+" units";
        return "covers only "+decimal(distance)+" units in "+decimal(probe_seconds)+" s without contact";
    }
    Json report() const {
        return {{"clear",clear()},{"contact",contact},{"distance",rounded(distance)},{"steps",steps},
                {"firstMotionSeconds",moved_at ? Json(rounded(*moved_at)) : Json()},
                {"blockedBy",obstacle ? Json(*obstacle) : Json()}};
    }
};

Probe probe(World world, bool forward) {
    const auto& vehicle = world.configuration.vehicle;
    const auto start = world.pose.position;
    Probe result{2*body_half_length*vehicle.radius/body_radius};
    const double limit = world.configuration.fidelity.startup_lag_ms/1000+probe_seconds;
    // End at the first tick covering the requested interval. Accumulated
    // time can still be just below 3 seconds after 180 steps at 60 Hz.
    const auto ticks = static_cast<std::size_t>(std::ceil(limit*world.configuration.fps-1e-9));
    world.input = {forward,!forward,0,1};
    while (!result.clear() && world.frame < ticks) {
        world.step();
        result.contact |= world.last_step.contact_limited;
        result.distance = std::hypot(world.pose.position.x-start.x,world.pose.position.z-start.z);
        if (result.distance > 0 && !result.moved_at) result.moved_at = world.simulation_time;
    }
    result.steps = world.frame;
    if (result.clear() || !result.contact) return result;
    // Ask the collision test what occupies the next millimetre.
    const double ahead = forward ? .001 : -.001;
    auto pose = world.pose;
    pose.position = {pose.position.x+ahead*pose.direction.x,pose.position.z+ahead*pose.direction.z};
    result.obstacle = "an obstacle";
    try { validate_vehicle_pose(pose,vehicle,*world.configuration.map); }
    catch (const PoseConflict& conflict) { result.obstacle = in_the_way(conflict); }
    return result;
}

// Shares of the picture close to either end of its range, and the contrast
// between neighbouring regions. Averages over regions keep sensor noise and
// fine texture from passing for structure.
struct View {
    static constexpr double black = 16, white = 250, mostly = .5, least_contrast = 20;
    double dark = 0, bright = 0, contrast = 0;
};

View measure(const std::vector<unsigned char>& rgb, ImageSize size) {
    constexpr int columns = 16, rows = 12;
    std::array<std::array<double,columns>,rows> sum{}, count{};
    View view;
    std::size_t at = 0;
    for (int y=0;y<size.height;++y)
        for (int x=0;x<size.width;++x,at+=3) {
            const double luma = .299*rgb[at]+.587*rgb[at+1]+.114*rgb[at+2];
            view.dark += luma < View::black;
            view.bright += luma > View::white;
            const int row = y*rows/size.height, column = x*columns/size.width;
            sum[row][column] += luma;
            ++count[row][column];
        }
    view.dark /= double(size.width)*size.height;
    view.bright /= double(size.width)*size.height;
    std::vector<double> differences;
    auto mean = [&](int row, int column) { return sum[row][column]/count[row][column]; };
    for (int row=0;row<rows;++row)
        for (int column=0;column<columns;++column) {
            if (row) differences.push_back(std::abs(mean(row,column)-mean(row-1,column)));
            if (column) differences.push_back(std::abs(mean(row,column)-mean(row,column-1)));
        }
    const auto high = differences.begin()+differences.size()*95/100;
    std::nth_element(differences.begin(),high,differences.end());
    view.contrast = *high;
    return view;
}

class Checker {
public:
    Checker(ImageRequest image, std::shared_ptr<const AssetCatalog> assets, std::shared_ptr<const Renderer> renderer)
        : image_(image), assets_(std::move(assets)), renderer_(std::move(renderer)) {
        result_.report = {{"status","ok"},{"problems",Json::array()}};
    }

    // Every step needs the one before it, so the first error ends the case.
    CheckedCase run(const Json& map, const Json& patch) {
        const char* stage = "map";
        try {
            // A patch would silently turn anything else into an object.
            if (!map.is_object()) throw std::invalid_argument("Expected a JSON object in the map file");
            result_.scene = varied_scene(map,patch);
            const auto start = spawned(result_.scene,assets_);
            report()["starts"]["spawn"] = "fits";
            report()["stepSeconds"] = start.next_step_interval();
            check_tour();
            for (const auto& note : map_notes(result_.scene,*start.configuration.map)) problem("warning",note.code,note.message);
            stage = "drive";
            const auto forward = probe(start,true), reverse = probe(start,false);
            check_motion(forward,reverse);
            stage = "camera";
            check_camera(forward.steps);
        } catch (const PoseConflict& conflict) {
            report()["starts"]["spawn"] = "blocked";
            problem("error","spawn","The car does not fit at spawn. In the way: "+in_the_way(conflict));
        } catch (const DocumentError& error) {
            // Report the collected problems together with their field paths.
            for (const auto& mistake : error.problems) {
                problem("error",stage,mistake.message);
                report()["problems"].back()["field"] = mistake.path;
            }
        } catch (const std::exception& error) {
            problem("error",stage,error.what());
        }
        return std::move(result_);
    }

    CheckedCase reject(const std::string& reason) {
        problem("error","map",reason);
        return std::move(result_);
    }

private:
    ImageRequest image_;
    std::shared_ptr<const AssetCatalog> assets_;
    std::shared_ptr<const Renderer> renderer_;
    CheckedCase result_;

    Json& report() { return result_.report; }
    void problem(const std::string& severity, const std::string& code, const std::string& message) {
        report()["problems"].push_back({{"severity",severity},{"code",code},{"message",message}});
        if (report().at("status") != "error") report()["status"] = severity;
    }

    void check_tour() {
        auto& tour = report()["starts"]["tour"];
        tour = "none";
        if (!result_.scene.contains("tour")) return;
        std::string reason;
        try { World(result_.scene,assets_); }
        catch (const PoseConflict& conflict) { reason = "In the way of the tour: "+in_the_way(conflict); }
        catch (const std::exception& error) { reason = std::string("Tour: ")+error.what(); }
        tour = reason.empty() ? "fits" : "blocked";
        if (!reason.empty())
            problem("warning","tour","Drives from spawn work, but the server and the tour refuse this map. "+reason);
    }

    void check_motion(const Probe& forward, const Probe& reverse) {
        report()["probe"] = {{"carLength",forward.length},{"forward",forward.report()},{"reverse",reverse.report()}};
        if (forward.clear()) return;
        const char* code = !forward.obstacle ? "slow" : reverse.obstacle ? "boxed-in" : "forward";
        problem("warning",code,"Forward "+forward.describe()+". Reverse "+reverse.describe());
    }

    // Use the driver's own interface. A second session repeats the first
    // exposure and takes another one after the forward probe.
    void check_camera(std::size_t steps) {
        const auto observe = R"({"type":"observe"})";
        const LockstepOptions options{image_,false};
        Lockstep first(result_.scene,assets_,renderer_,options), again(result_.scene,assets_,renderer_,options);
        const auto seen = first.respond(observe), repeated = again.respond(observe);
        result_.image = *seen.image;
        auto& exposures = report()["exposures"] = Json::array();
        auto record = [&](const Lockstep::Reply& reply) {
            auto header = reply.header;
            header.erase("type");
            header["jpegFnv32"] = recording_checksum(*reply.image);
            exposures.push_back(std::move(header));
        };
        record(seen);
        const bool same = seen.header == repeated.header && *seen.image == *repeated.image;
        report()["firstImageRepeats"] = same;
        if (!same) problem("error","camera","A second drive started with a different image");

        for (std::size_t at=0;at<steps;) {
            const auto count = std::min(steps-at,Lockstep::max_action_steps);
            again.respond(Json{{"type","act"},{"frameIndex",at},{"steps",count},{"motion","forward"},
                               {"steering",0},{"throttle",1}}.dump());
            at += count;
        }
        record(again.respond(observe));

        const ImageSize size{image_.width,image_.height};
        const auto view = measure(decode_jpeg(result_.image,size),size);
        report()["firstView"] = {{"nearBlack",rounded(view.dark,1000)},{"nearWhite",rounded(view.bright,1000)},
                                 {"contrast",rounded(view.contrast,10)}};
        if (view.dark >= View::mostly)
            problem("warning","dark","Most of the first image is nearly black. Check the light of the map");
        else if (view.bright >= View::mostly)
            problem("warning","bright","Most of the first image is nearly white. Check the light of the map");
        else if (view.contrast < View::least_contrast)
            problem("warning","flat","The first image has hardly any contrast. Check the light and what the camera faces");
    }
};
}

CheckedCase check_case(const Json& map, const Json& patch, const ImageRequest& image,
                       std::shared_ptr<const AssetCatalog> assets, std::shared_ptr<const Renderer> renderer) {
    return Checker(image,std::move(assets),std::move(renderer)).run(map,patch);
}

CheckedCase unreadable_case(const std::string& reason) {
    return Checker({},{},{}).reject(reason);
}
}
