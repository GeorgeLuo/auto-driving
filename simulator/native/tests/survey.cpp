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

static void check_world(const char* path, const char* directory) {
    auto assets = std::make_shared<const sim::AssetCatalog>(sim::load_asset_catalog(directory));
    check_slalom(std::filesystem::path(path).parent_path(),assets);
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
