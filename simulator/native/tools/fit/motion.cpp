// Replay sparse camera intervals with the same steering and swept contacts as World::step.
#include "scene/asset_loader.hpp"
#include "server/world.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

// The photograph fitter works on the flat room. Export the active prisms
// once so the optimizer can evaluate many candidate poses in one array.
static sim::Json geometry(const sim::World& world) {
    const auto& map = *world.configuration.map;
    if (map.raised_floor) throw std::invalid_argument("Registration requires a level floor");
    const auto& vehicle = world.configuration.vehicle;
    const auto band = sim::body_band(world.pose,vehicle,map);
    auto solids = sim::Json::array();
    sim::for_each_solid(map,[&](const sim::ObjectInstance& object, const sim::Solid& solid) {
        if (!sim::intersects(solid,band)) return;
        const auto& p = solid.pose;
        const auto& shape = solid.shape;
        solids.push_back({{"id",object.id}, {"x",p.position.x}, {"z",p.position.z},
                          {"rotation",p.rotation}, {"width",shape.width}, {"depth",shape.depth},
                          {"circular",shape.circular}});
    });
    const double scale = vehicle.radius/sim::body_radius;
    return {{"solids",std::move(solids)}, {"corner",sim::body_corner*scale},
            {"coreHalfLength",(sim::body_half_length-sim::body_corner)*scale},
            {"coreHalfWidth",(sim::body_half_width-sim::body_corner)*scale}};
}

int main(int argc, char** argv) {
    try {
        const bool describe = argc == 3 && std::string_view(argv[2]) == "--geometry";
        if (!describe && argc != 2)
            throw std::invalid_argument("usage: native-fit-motion MAP [--geometry]");
        auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(SIM_ASSETS));
        const sim::World initial(sim::read_json(argv[1]), std::move(assets));
        if (describe) {
            std::cout << geometry(initial).dump() << '\n';
            return 0;
        }
        auto intervals = sim::Json::parse(std::cin);
        for (const auto& interval : intervals) {
            auto world = initial;
            const auto& start = interval.at("start");
            double heading = start.at(2);
            world.pose = {{start.at(0), start.at(1)}, {std::cos(heading), std::sin(heading)}};
            for (const auto& command : interval.at("commands")) {
                double throttle = command.at("throttle");
                // The recorded Donkey positive steering turns right. Chase positive turns left.
                world.input = {throttle > 0, throttle < 0, -command.at("steering").get<double>(), std::abs(throttle)};
                for (int i = 0; i < command.at("steps").get<int>(); ++i) world.step();
            }
            auto pose = world.pose;
            std::cout << sim::Json::array({pose.position.x, pose.position.z,
                std::atan2(pose.direction.z, pose.direction.x)}).dump() << '\n';
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
