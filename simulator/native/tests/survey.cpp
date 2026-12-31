#include "lab/survey.hpp"
#include "scene/asset_loader.hpp"
#include "scene/asset_json.hpp"
#include "server/world.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>

using sim::lab::Survey;
using Cell = Survey::Cell;

static void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

static bool close(double a, double b) {
    return std::abs(a - b) < 1e-10;
}

static bool same(sim::Vec a, sim::Vec b) {
    return a.x == b.x && a.z == b.z;
}

static void compare(const Survey& a, const Survey& b) {
    check(a.cells() == b.cells() && a.free_area() == b.free_area(), "Survey grid differs");
    check(same(a.origin(), b.origin()) && a.fan().size() == b.fan().size(), "Survey origin or size differs");
    for (size_t i = 0; i < a.fan().size(); ++i) {
        const auto& x = a.fan()[i];
        const auto& y = b.fan()[i];
        check(same(x.end, y.end) && x.hit == y.hit, "Survey returns differ");
    }
}

static sim::Map room(double width = 20, double depth = 20) {
    return {width, depth, {}, {}, "floor", {}};
}

static sim::ObjectInstance box(sim::Vec center, double width, double depth, double rotation = 0) {
    auto asset = std::make_shared<sim::Asset>();
    asset->collision = sim::CollisionBox{width, depth};
    return {"box", {center, rotation}, asset, {}, {}};
}

static void check_grid(const Survey& survey) {
    int free = 0;
    for (int row = 0; row < Survey::side; ++row) {
        for (int column = 0; column < Survey::side; ++column) {
            auto value = survey.cells()[row * Survey::side + column];
            check(survey.cell(Survey::center(column, row)) == value, "Cell center lookup and iteration disagree");
            if (value == Cell::free) ++free;
        }
    }
    check(close(survey.free_area(), free * .05 * .05), "Area must count each free cell once");
}

constexpr sim::VehiclePose north{{0, 0}, {0, -1}};

static void check_sector() {
    Survey survey;
    check(survey.fan().empty() && survey.free_area() == 0 &&
          std::all_of(survey.cells().begin(), survey.cells().end(), [](Cell c) { return c == Cell::unknown; }),
          "No observations before spawn");
    check(Survey::side == 240 && close(Survey::center(0, 0).z, -5.975) &&
          close(Survey::center(239, 0).x, 5.975), "Fixed grid resolution and orientation");
    survey.observe(room(), north);
    const auto& rays = survey.fan();
    check(rays.size() == 121 && close(rays.front().end.x, -3 / std::sqrt(2.0)) &&
          close(rays.back().end.x, 3 / std::sqrt(2.0)) && close(rays[60].end.z, -3),
          "North-facing 90 degree fan runs from west to east");
    for (const auto& ray : rays)
        check(!ray.hit && close(std::hypot(ray.end.x, ray.end.z), 3), "Maximum range is a miss");
    check(survey.cell({0, -2.98}) == Cell::free && survey.cell({0, -3.02}) == Cell::unknown &&
          survey.cell({0, .12}) == Cell::unknown && survey.cell({1.4, -1}) == Cell::unknown,
          "Only observed floor inside the sector");
    check(std::abs(survey.free_area() - 9 * sim::pi / 4) < .35, "Empty sector area within edge-cell tolerance");
    check_grid(survey);
    Survey first = survey;
    survey.observe(room(80, 80), {{0, 0}, {0, -2}});
    compare(first, survey);
    survey.observe(room(), {{0, 0}, {1, 0}});
    check(survey.cell({1, 0}) == Cell::free && survey.cell({0, -2}) == Cell::free &&
          survey.free_area() > first.free_area(), "Turning adds observations without clearing old evidence");
    check_grid(survey);
    survey.reset();
    compare(survey, Survey{});
}

static void check_occlusion() {
    auto map = room();
    map.objects.push_back(box({0, -1.05}, 2.5, .1));
    Survey front;
    front.observe(map, north);
    for (const auto& ray : front.fan()) {
        check(ray.hit && close(ray.end.z, -1) && front.cell(ray.end) == Cell::hit,
              "Every return lies on the near face");
    }
    check(front.cell({0, -.925}) == Cell::free && front.cell({0, -1}) == Cell::hit,
          "Free path before the observed surface");
    for (int row = 0; row < Survey::side; ++row)
        if (Survey::center(0, row).z < -1)
            for (int column = 0; column < Survey::side; ++column)
                check(front.cell(Survey::center(column, row)) == Cell::unknown, "Behind the wall stays unknown");

    map.objects.insert(map.objects.begin(), box({0, -2}, 5, .1));
    Survey crowded;
    crowded.observe(map, north);
    compare(front, crowded);
    std::reverse(map.objects.begin(), map.objects.end());
    crowded.reset();
    crowded.observe(map, north);
    compare(front, crowded);

    map.objects.front() = box({0, -1.05}, .5, .1);
    Survey gap;
    gap.observe(map, north);
    check(gap.cell({0, -1.5}) == Cell::unknown && gap.cell({.9, -1.5}) == Cell::free &&
          close(gap.fan().back().end.z, -1.95), "See around a blocker only along unobstructed rays");
    gap.observe(map, {{1, -1.5}, {-1, 0}});
    check(gap.cell({0, -1.5}) == Cell::free && gap.cell({0, -1}) == Cell::hit,
          "New vantage reveals the shadow and preserves prior hits");
    check_grid(gap);
}

static void check_rotation() {
    auto map = room();
    map.objects.push_back({"missing", {{0, -.1}, 0}, nullptr, {}, {}});
    auto visual = std::make_shared<sim::Asset>();
    visual->visuals.emplace_back();
    map.objects.push_back({"visual", {{0, -.2}, 0}, visual, {}, {}});
    map.objects.push_back(box({.25, -1.25}, 2, .4, sim::pi / 4));
    Survey survey;
    survey.observe(map, north);
    const auto& middle = survey.fan()[Survey::ray_count / 2];
    // Local z on the center ray equals (1 - distance) / sqrt(2).
    check(middle.hit && close(middle.end.z, -1 + .2 * std::sqrt(2.0)),
          "Signed object rotation, null asset and absent collision");
    check(survey.cell({0, -1.3}) == Cell::unknown, "No observations through a rotated footprint");
    auto thin = room();
    thin.objects.push_back(box({0, -1.2345}, .002, .001));
    survey.reset();
    survey.observe(thin, north);
    check(close(survey.fan()[60].end.z, -1.234) && !survey.fan()[59].hit && !survey.fan()[61].hit,
          "Sub-cell first hit without interpolating between beams");
    check(survey.cell({0, -1.234}) == Cell::hit, "A hit takes precedence over neighboring free rays");
    check_grid(survey);
}

static void check_boundaries() {
    Survey survey;
    survey.observe(room(6, 2), {{.5, .25}, {0, -1}});
    check(same(survey.origin(), {.5, .25}) && same(survey.fan()[60].end, {.5, -1}) &&
          survey.cell({.5, -1}) == Cell::hit && survey.cell({.5, -1.1}) == Cell::unknown,
          "Map row boundary stops rays at the perimeter");
    survey.observe(room(6, 2), {{0, 0}, {1, 0}});
    check(survey.fan()[60].hit && survey.cell({3, 0}) == Cell::hit &&
          close(survey.fan().back().end.z, 1), "Column boundary at maximum range and nearer side wall");
    survey.reset();
    // The computed endpoint can land a few ulps north of an exact grid line.
    survey.observe(room(10, 92 * Survey::resolution), {{0, .55}, {0, -1}});
    check(survey.cell({0, -2.275}) == Cell::hit && survey.cell({0, -2.325}) == Cell::unknown,
          "Roundoff must not move a boundary return behind the wall");
    survey.reset();
    survey.observe(room(), {{6.2, .2}, {-1, 0}});
    check(survey.cell({5.98, .2}) == Cell::free && survey.cell({6.1, .2}) == Cell::unknown &&
          survey.cell({-5.98, .2}) == Cell::unknown, "Crop crossing segments without wrapping or inventing hits");
    check_grid(survey);
}

static void check_slalom(const std::filesystem::path& maps, const std::shared_ptr<const sim::AssetCatalog>& assets) {
    auto post = assets->objects.at("slalom");
    const auto& foot = post->visuals.at(0);
    check(foot.shape == sim::Shape::cylinder && foot.width == .38 && foot.depth == .38 &&
          foot.offset.x == 0 && foot.offset.z == 0 && post->collision && post->collision->circular &&
          post->collision->width == foot.width && post->collision->depth == foot.depth,
          "Footprint differs from the visible slalom base");
    for (const auto& part : post->visuals)
        check(part.shape == sim::Shape::cylinder && part.width <= foot.width && part.depth <= foot.depth &&
              part.offset.x == 0 && part.offset.z == 0 && part.pitch == 0 && part.roll == 0,
              "Slalom geometry overhangs the foot");
    for (const auto& bad : std::vector<sim::Json>{
            {{"type","circle"},{"diameter",0}}, {{"type","circle"},{"diameter",true}},
            {{"type","circle"},{"diameter",.38},{"width",.38}},
            {{"type","circle"},{"width",.38},{"depth",.38}},
            {{"type","box"},{"width",.38},{"depth",.38},{"diameter",.38}}}) {
        bool rejected = false;
        try { sim::read_collision(bad); } catch (const std::exception&) { rejected = true; }
        check(rejected,"Invalid collision shape accepted");
    }

    sim::World world(sim::read_json(maps/"switchyard.json"),assets);
    const auto& map = *world.configuration.map;
    Survey survey;
    constexpr double x = .92, z = 1.46, radius = .19;
    for (double offset : {0.,-.12,.12,-radius,radius}) {
        survey.observe(map,{{x+offset,z+1},{0,-1}});
        auto ray = survey.fan()[Survey::ray_count/2];
        check(ray.hit && close(ray.end.z,z+std::sqrt((radius-offset)*(radius+offset))) &&
              close(std::hypot(ray.end.x-x,ray.end.z-z),radius),"Ray missed round foot surface");
    }
    // The old corner lay on this line but the circle is .225 U away.
    double u = 1/std::sqrt(2.);
    survey.observe(map,{{x+1.225*u,z-.775*u},{-u,u}});
    check(!survey.fan()[Survey::ray_count/2].hit,"Survey returned a phantom corner");
}

// Drive and scan the same local line through an isolated, rotated asset.
// The scan has no vehicle width. A center ray can fit where the chassis cannot.
static void check_furniture(const sim::AssetCatalog& assets) {
    const sim::VehicleSettings small{2,.46,.046,.6,.09}, large{2,.46,.26,.6,.206};
    const sim::Pose2 pose{{.53,-.41},.63};
    const double c = std::cos(pose.rotation), s = std::sin(pose.rotation);
    auto place = [&](const char* name) {
        auto map = room();
        map.objects.push_back({name,pose,assets.objects.at(name),{},{}});
        return map;
    };
    auto approach = [&](double x, double z = 1.) {
        auto p = sim::rotate({x,z},c,s);
        return sim::VehiclePose{{pose.position.x+p.x,pose.position.z+p.z},sim::rotate({0,-1},c,s)};
    };
    auto pass = [&](const char* name, double x, sim::VehicleSettings vehicle) {
        auto map = place(name);
        const auto start = approach(x);
        sim::validate_vehicle_pose(start,vehicle,map);
        auto step = sim::step_vehicle_detailed(start,{true,false,0,1},vehicle,map);
        sim::validate_vehicle_pose(step.pose,vehicle,map);
        return !step.contact_limited && close(step.signed_distance,vehicle.speed);
    };
    auto scan = [&](const char* name, double x, sim::VerticalBand band) {
        Survey survey;
        survey.observe(place(name),approach(x),band);
        auto ray = survey.fan()[Survey::ray_count/2];
        auto p = sim::rotate({ray.end.x-pose.position.x,ray.end.z-pose.position.z},c,-s);
        check(close(p.x,x) && (ray.hit || close(p.z,-2)), "Survey left its local scan line");
        return p.z;
    };
    const auto low = sim::body_band(north,small,room()), high = sim::body_band(north,large,room());
    check(close(low.top,.09+.012*.046/.26) && close(high.top,.218), "Camera cap affects clearance");
    check(pass("cluttered-desk",0,small) && !pass("cluttered-desk",.57,small) &&
          pass("studio-desk",0,large) && !pass("studio-desk",.886,large), "Desk supports and openings");
    check(close(scan("cluttered-desk",0,low),-2) && close(scan("cluttered-desk",.57,low),.27) &&
          close(scan("cluttered-desk",0,high),-.26) && close(scan("studio-desk",.886,high),.315),
          "Desk sides, legs and elevated back panel must stop rays at the visible face");

    const auto& foot = assets.objects.at("platform-bed")->visuals.at(2);
    check(pass("platform-bed",.29,small) && !pass("platform-bed",foot.offset.x,small) &&
          close(scan("platform-bed",foot.offset.x,low),foot.offset.z+foot.depth/2) &&
          close(scan("platform-bed",.29,low),-2), "Bed frame clears the camera but elliptic feet are solid");
    check(close(scan("office-chair",.074,low),.2505) && close(scan("office-chair",.135,low),.011) &&
          close(scan("office-chair",0,low),.04) && close(scan("office-chair",0,{.1,.2}),.0275),
          "Office chair casters, spokes, hub and spindle");
    auto chair = place("office-chair");
    auto gap = approach(.135,.16);
    sim::validate_vehicle_pose(gap,small,chair);
    auto stop = sim::step_vehicle_detailed(gap,{true,false,0,1},small,chair);
    check(stop.contact_limited && close(stop.signed_distance,.16-.011-.235*.046/.26),
          "The car fits between the spokes and stops against the next spoke");
    check(pass("dining-chair",0,small) && !pass("dining-chair",0,large) &&
          close(scan("dining-chair",0,high),-2), "The larger chassis cannot fit a .314 U gap");
    check(pass("three-leg-stool",-.055,small) && !pass("three-leg-stool",-.055,large),
          "The stool has a narrow lane between its splayed legs");
    check(pass("studio-bench",0,small) && !pass("studio-bench",0,large) &&
          pass("studio-sofa",0,small) && !pass("studio-sofa",0,large) && !pass("studio-shelf",.3,small),
          "Low shelves and upholstered bases have distinct underside heights");
    check(close(scan("studio-bench",0,{0,.134}),-2) && close(scan("studio-bench",0,high),.2775) &&
          close(scan("studio-sofa",0,high),.46), "Only positive vertical overlap stops the scan");
    auto lamp = scan("studio-lamp",0,{.33,.48});
    check(close(scan("studio-coffee",0,high),.3465) && close(scan("studio-coffee",0,{0,.37}),.428) &&
          close(scan("studio-lamp",0,high),.261) && lamp > .19 && lamp < .212,
          "Height slices follow the slope of tripod supports and the table underside");
    check(close(scan("studio-plant",0,high),.1675) && close(scan("studio-ball",0,high),.0585) &&
          close(scan("wood-post",0,high),.0675) && close(scan("studio-kilim",0,high),-2),
          "Round bases stop rays while decorative rugs remain traversable");
}

static void check_world(const char* path, const char* directory) {
    auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(directory));
    check_slalom(std::filesystem::path(path).parent_path(),assets);
    check_furniture(*assets);
    sim::World world(sim::read_json(path), assets);
    const auto before = world.native_state();
    Survey survey;
    survey.observe(*world.configuration.map, world.pose);
    check(world.native_state() == before, "Survey must leave the simulator unchanged");
    check(survey.cell({0, 2}) == Cell::free && survey.cell({0, .2}) == Cell::unknown &&
          survey.fan()[60].hit && survey.fan()[60].end.z > .35 && survey.fan()[60].end.z < .4,
          "Default spawn sees the middle block's front face only");
    Survey replay;
    replay.observe(*world.configuration.map, world.pose);
    compare(survey, replay);
    check_grid(survey);

    sim::VehiclePose wall{{0,-3.5},{0,-1}};
    survey.observe(*world.configuration.map,wall);
    check(survey.fan()[60].hit && close(survey.fan()[60].end.z,-3.91),
          "A modeled boundary stops the scan at the inner wall face, before the map limit");
    auto vehicle = world.configuration.vehicle;
    vehicle.speed = 1;
    auto stop = sim::step_vehicle_detailed(wall,{true,false,0,1},vehicle,*world.configuration.map);
    check(stop.contact_limited && close(stop.pose.position.z,-3.91+.235*vehicle.radius/.26),
          "Front bumper stops at the observed inner wall face");
}

int main(int argc, char** argv) {
    try {
        check(argc == 3, "Expected default map and asset directory");
        check_sector();
        check_occlusion();
        check_rotation();
        check_boundaries();
        check_world(argv[1], argv[2]);
        std::cout << "PASS: survey geometry, evidence, replay and reset\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
