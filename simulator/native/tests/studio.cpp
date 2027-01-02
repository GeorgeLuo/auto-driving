#include "scene/asset_loader.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <utility>

using sim::Json;

static void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

static void check_point(const sim::AssetCatalog& assets, const sim::Renderer& renderer) {
    // One pixel looking straight down at a white Lambertian floor.
    sim::Map map{10,10,{},assets.materials,"floor",{}};
    map.materials.at("floor") = {{100,100,100},{}};
    map.light.ambient = .2;
    map.light.directionals.front().intensity = 0;
    auto sample = [&] {
        sim::CameraPose camera{{0,2,0},{0,-1},{sim::pi/2,50,.01,8}};
        return renderer.render(std::make_shared<const sim::Map>(map),camera,{1,1}).channels;
    };
    auto dark = sample();
    check(dark[0] == 20, "Ambient floor reference");
    sim::PointLight point;
    point.position = {0,1,0};
    point.color = {255,128,0};
    map.light.points.push_back(point);
    auto warm = sample();
    double fade = 1 - 1./256;
    check(std::abs(warm[0] - (20+50*fade*fade)) < 1e-9 && warm[0] > warm[1] && warm[2] == dark[2],
          "RGB channels follow finite-range falloff");
    auto& floor = map.materials.at("floor");
    floor.specular = .15;
    check(sample()[0] > warm[0], "Local highlight on a polished surface");
    floor.emission = .75;
    check(sample() == std::vector<double>({75,75,75}), "Luminous surfaces retain their own color");
    floor.emission = floor.specular = 0;
    auto& light = map.light.points.front();
    light.position.y = 2;
    check(sample()[0] < warm[0], "Irradiance decreases with distance");
    light.position.y = light.range;
    check(sample() == dark, "No contribution outside range");
    light.position = {1,1,0};
    auto lit = sample();
    auto block = std::make_shared<sim::Asset>();
    sim::VisualPart part;
    part.offset.y = .4;
    part.width = part.height = .2;
    part.depth = .06;
    part.material = "ink";
    block->visuals.push_back(part);
    map.objects.push_back({"slat",{{.5,0},0},block,{},{}});
    check(sample() == dark, "A visual slat blocks the point light even without collision");
    map.objects[0].pose.position.z = .094;
    check(sample() == lit, "Hard ray passes the slat");
    light.shadow_softness = .2;
    auto soft = sample();
    check(soft[0] > dark[0] && soft[0] < lit[0], "A partial emitter produces a penumbra");
    // Coincident copies have identical visibility. Cross the camera index
    // threshold, then crowd the emitters enough to force BVH fallback.
    sim::CameraPose tilted{{0,2,1},{0,-1},{1.05,65,.01,8}};
    auto image = [&] {
        return renderer.render(std::make_shared<const sim::Map>(map),tilted,{47,35}).channels;
    };
    auto expected = image();
    auto original = map.objects;
    for (int i=0;i<70;++i) map.objects.push_back(original.front());
    check(image() == expected, "Dense and sparse geometry agree on primary and shadow hits");
    auto plane = std::make_shared<sim::Asset>();
    sim::VisualPart slab;
    slab.offset.y = -.2;
    slab.width = slab.depth = 9;
    slab.height = .1;
    slab.material = "floor";
    plane->visuals.push_back(slab);
    for (int i=0;i<90;++i) map.objects.push_back({"floor",{{0,0},0},plane,{},{}});
    check(image() == expected, "Overlapping floor bounds preserve rendering through the fallback");
    map.objects = original;
    block->visuals.front().offset.y = 1.4;
    map.objects.front().pose.position = {1.5,0};
    light.shadow_softness = 0;
    check(sample() == lit, "Geometry behind the light cannot cast a shadow");
    light.intensity = 0;
    block->visuals.front().offset.y = 0;
    map.objects.front().pose.position = {.115,0};
    check(sample() == dark, "Ground contacts default off");
    map.light.contact_strength = .85;
    check(sample()[0] < dark[0], "Ambient contact next to the foot of a slat");
}

static void check_schema(Json map, const sim::AssetCatalog& assets) {
    auto& light = map.at("light");
    light.erase("points");
    auto plain = sim::load_map(map,assets);
    check(plain.light.points.empty() && !plain.light.directionals.empty(), "Optional local lights");
    light["points"] = Json::array();
    check(sim::load_map(map,assets).light.points.empty(), "Empty local light list");
    auto reject = [&](Json points) {
        light["points"] = std::move(points);
        try { sim::load_map(map,assets); }
        catch (const std::invalid_argument&) { return; }
        throw std::runtime_error("Accepted invalid local lighting");
    };
    Json valid = {{"position",{{"x",0},{"y",2},{"z",0}}}};
    light["points"] = {valid};
    check(sim::load_map(map,assets).light.points.front().range == 4, "Default local light range");
    reject(Json(9,valid));
    reject(nullptr);
    for (const auto& field : {"range","shadowStrength","intensity","shadowSoftness","unknown"}) {
        Json invalid = valid;
        invalid[field] = -1;
        reject({invalid});
    }
    light["contactStrength"] = 1.01;
    reject({valid});
    light["contactStrength"] = 0;
    valid["color"] = {255,256,0};
    reject({valid});
}

static void check_studio(const Json& document, const std::shared_ptr<const sim::AssetCatalog>& assets,
                         const sim::Renderer& renderer) {
    sim::World studio(document,assets);
    const auto& config = studio.configuration;
    check(document.at("scenarioId") == "studio" && config.fps == 60 && config.map->columns <= 12 &&
          config.map->rows <= 12 && config.map->light.points.size() >= 2, "Studio dimensions and lights");
    const auto original = studio.native_state();
    auto full = sim::render_rgb(studio,renderer,160,120);
    check(full == sim::render_rgb(studio,*sim::make_renderer("software",4),160,120),
          "The same RGB with one and four workers");
    auto variant = document;
    variant["map"]["light"].erase("points");
    sim::World simple(variant,assets);
    auto plain = sim::render_rgb(simple,renderer,160,120);
    size_t difference = 0;
    for (size_t i=0;i<full.size();++i) difference += std::abs(int(full[i])-int(plain[i]));
    check(difference > 4*full.size(), "Local lights have a measurable camera effect");
    check(full == sim::render_rgb(studio,renderer,160,120) && studio.native_state() == original,
          "Switching scenes preserves registration, pixels and simulation state");
    studio.start_tour();
    simple.start_tour();
    for (int i=0;i<420;++i) {
        studio.step();
        simple.step();
        check(!studio.last_step.contact_limited && studio.pose.position.x == simple.pose.position.x &&
              studio.pose.position.z == simple.pose.position.z, "Clear repeatable tour under either lighting");
    }
    variant = document;
    variant["fidelity"] = {{"raisedFloor",true}};
    sim::World raised(variant,assets);
    raised.input.forward = true;
    double lift = 0;
    for (int i=0;i<60;++i) {
        raised.step();
        check(!raised.last_step.contact_limited, "Clear drive over raised floor from spawn");
        lift = std::max(lift,raised.fidelity_state().lift);
    }
    check(lift > .05, "The drive crosses the raised floor");
    std::cout << "Studio local lighting mean absolute RGB difference " << double(difference)/full.size() << '\n';
}

int main(int argc, char** argv) {
    try {
        check(argc == 3,"Expected default map and asset directory");
        auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(argv[2]));
        auto studio = sim::read_json(std::filesystem::path(argv[1]).parent_path()/"studio.json");
        auto renderer = sim::make_renderer("software",1);
        check_point(*assets,*renderer);
        check_schema(studio.at("map"),*assets);
        check_studio(studio,assets,*renderer);
        std::cout << "PASS: studio lighting, shadows, clearance and registration\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
