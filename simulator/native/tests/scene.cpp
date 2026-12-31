#include "scene/asset_loader.hpp"
#include "server/protocol.hpp"
#include "server/renderers.hpp"
#include "tools/bench/stress.hpp"
#include <algorithm>
#include <future>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

using sim::Json;

static void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

static void check_invalid_assets(const std::filesystem::path& directory) {
    const auto original = sim::read_json(directory/"tool-case.gltf");
    auto reject = [&](const Json& document, std::string_view expected, const char* extension = ".gltf") {
        const auto fixture = std::filesystem::current_path()/
            ("invalid-asset-"+std::to_string(sim::monotonic_us())+extension);
        std::ofstream output(fixture);
        output << document;
        output.close();
        check(bool(output),"Wrote the test asset");
        try {
            if (fixture.extension() == ".json") sim::JsonAssetLoader{}.load(fixture);
            else sim::GltfAssetLoader{}.load(fixture);
        } catch (const std::invalid_argument& error) {
            std::filesystem::remove(fixture);
            check(std::string_view(error.what()).find(expected) != std::string_view::npos,
                  "Asset was rejected for the expected reason");
            return;
        }
        std::filesystem::remove(fixture);
        throw std::runtime_error("Invalid asset was accepted");
    };
    auto wrapped_view = original;
    wrapped_view["bufferViews"][2]["byteOffset"] = UINT64_MAX-7; // Adding the label's 12 bytes of indices would wrap.
    reject(wrapped_view,"buffer view range");
    auto wrapped_accessor = original;
    wrapped_accessor["accessors"][2]["count"] = UINT64_MAX/2+1;
    reject(wrapped_accessor,"accessor range");
    auto missing_positions = original;
    missing_positions["accessors"][0].erase("bufferView");
    reject(missing_positions,"buffer-backed glTF POSITION");
    auto missing_uv = original;
    missing_uv["materials"][0].erase("extras"); // Use the embedded image instead of the catalog material.
    missing_uv["meshes"][0]["primitives"][0]["attributes"].erase("TEXCOORD_0");
    reject(missing_uv,"missing TEXCOORD_0");
    auto transparent = original;
    transparent["materials"][0]["alphaMode"] = "BLEND";
    reject(transparent,"opaque glTF material");

    auto chair = sim::read_json(directory/"office-chair.json");
    for (auto indices : {Json::array(),Json::array({-1}),Json::array({0,0}),Json::array({4,1}),
                         Json::array({1.5}),Json::array({true}),Json::array({chair.at("visuals").size()})}) {
        chair["collision"]["indices"] = indices;
        reject(chair,"collision part indices",".json");
    }
    chair["collision"] = {{"type","parts"},{"indices",Json::array({0})}};
    chair["visuals"][0]["pitchRadians"] = .2;
    reject(chair,"upright box",".json");
}

static Json named_map(Json config) {
    auto& map = config.at("map");
    map["instances"] = Json::array();
    for (const auto& obstacle : map.at("obstacles")) {
        auto id = obstacle.at("id").get<std::string>();
        auto asset = id;
        if (obstacle.at("boundary").get<bool>())
            asset = id == "room-wall-north" || id == "room-wall-south" ? "room-wall-horizontal" : "room-wall-vertical";
        map["instances"].push_back({{"asset",asset},{"id",id},{"x",obstacle.at("x")},
            {"z",obstacle.at("z")},{"rotationRadians",obstacle.at("rotationRadians")}});
    }
    map.erase("obstacles");
    return config;
}

static void check_assets(const Json& config, const std::shared_ptr<const sim::AssetCatalog>& catalog,
                         const sim::Renderer& renderer) {
    sim::World legacy(config,catalog);
    sim::World named(named_map(config),catalog);
    auto pixels = sim::render_rgb(legacy,renderer,160,120);
    check(pixels == sim::render_rgb(named,renderer,160,120),"Named assets reproduce legacy visuals");

    auto visual_only_catalog = std::make_shared<sim::AssetCatalog>(*catalog);
    auto block = std::make_shared<sim::Asset>(*catalog->objects.at("middle-medium-block"));
    block->collision.reset();
    visual_only_catalog->objects.at("middle-medium-block") = block;
    sim::World visual_only(named_map(config),visual_only_catalog);
    check(pixels == sim::render_rgb(visual_only,renderer,160,120),"Collision changes preserve visuals");

    auto collision_only_catalog = std::make_shared<sim::AssetCatalog>(*catalog);
    auto hidden_block = std::make_shared<sim::Asset>(*catalog->objects.at("middle-medium-block"));
    hidden_block->visuals.clear();
    collision_only_catalog->objects.at("middle-medium-block") = hidden_block;
    sim::World collision_only(named_map(config),collision_only_catalog);
    check(pixels != sim::render_rgb(collision_only,renderer,160,120),"Visual changes affect pixels");

    auto drive = [](sim::World& world) {
        world.playing = false;
        sim::command(world,"set-chaser-input",{{"motion","forward"}});
        sim::command(world,"step",{{"frames",120}});
        return world.native_state().at("pose");
    };
    auto pose = drive(legacy);
    check(pose == drive(named),"Named assets reproduce legacy contact");
    check(pose == drive(collision_only),"Visual changes preserve contact");
    check(pose != drive(visual_only),"A visual-only object does not block the car");
}

static void check_showcase(const char* extended, const char* original,
                           const std::shared_ptr<const sim::AssetCatalog>& catalog,
                           const sim::Renderer& renderer) {
    sim::World showcase(sim::read_json(extended),catalog), boxes(sim::read_json(original),catalog);
    // Construct the benchmark's miniature copies without running a benchmark.
    const auto scaled = bench::stress_map(showcase);
    auto lookup = [&](const std::string& id) -> const sim::Asset& {
        for (const auto& obj : scaled.objects)
            if (obj.id == id) return *obj.asset;
        throw std::runtime_error("Missing showcase object " + id);
    };
    const auto& full = lookup("stool");
    const auto& mini = lookup("stool-stress-1");
    const double scale = mini.visuals.front().width/full.visuals.front().width;
    check(scale > 0 && scale < 1 && !full.solids.empty() && full.solids.size() == mini.solids.size(),
          "The benchmark keeps each structural support");
    auto matches = [scale](double a, double b) { return std::abs(a*scale-b) < 1e-12; };
    for (size_t i=0;i<full.solids.size();++i) {
        const auto& a = full.solids[i];
        const auto& b = mini.solids[i];
        check(matches(a.pose.position.x,b.pose.position.x) && matches(a.pose.position.z,b.pose.position.z) &&
              matches(a.shape.width,b.shape.width) && matches(a.shape.depth,b.shape.depth) &&
              matches(a.bottom,b.bottom) && matches(a.top,b.top) && a.pose.rotation == b.pose.rotation &&
              a.shape.circular == b.shape.circular,"Scaled supports follow the visible geometry");
    }
    showcase.input = boxes.input = {true,false,.57,1};
    check(sim::render_jpeg(showcase,renderer,{160,120,.8}) != sim::render_jpeg(boxes,renderer,{160,120,.8}),
          "Showcase changes the camera image");
    for (int i=0;i<420;++i) {
        showcase.step();
        boxes.step();
        auto a = showcase.pose, b = boxes.pose;
        check(a.position.x == b.position.x && a.position.z == b.position.z &&
              a.direction.x == b.direction.x && a.direction.z == b.direction.z,
              "The showcase leaves the tour circle clear");
    }
}

static void check_case(const sim::Asset& asset) {
    check(asset.collision && !asset.collision->circular &&
          asset.collision->width == .52 && asset.collision->depth == .39,
          "The tool case keeps its separate rectangular footprint");
    check(!asset.visuals.empty(),"The tool case has visual geometry");
    const auto& label = asset.visuals.front();
    check(label.material == "case-label" && label.mesh && label.mesh->triangles.size() == 2 &&
          label.mesh->positions.size() == 4 && label.mesh->uv.size() == 4,
          "The inventory label shares indexed corners with UVs");
    const auto& mesh = *label.mesh;
    for (size_t i=0;i<mesh.positions.size();++i) {
        auto p = mesh.positions[i];
        check(std::abs(p.x-(mesh.uv[i].u-.5)*.134) < 1e-6 &&
              std::abs(p.y-(.178-mesh.uv[i].v*.134)) < 1e-6 &&
              std::abs(p.z-.1855) < 1e-6,"The square label faces forward with upright UVs");
    }
    size_t triangles = 0;
    sim::Vec3 low{1,1,1}, high{-1,-1,-1};
    for (const auto& part : asset.visuals) {
        check(part.shape == sim::Shape::mesh && part.mesh,"The case uses rigid meshes");
        triangles += part.mesh->triangles.size();
        for (auto p : part.mesh->positions) {
            low = {std::min(low.x,p.x),std::min(low.y,p.y),std::min(low.z,p.z)};
            high = {std::max(high.x,p.x),std::max(high.y,p.y),std::max(high.z,p.z)};
        }
    }
    check(triangles <= 400,"The portable tool case stays within its triangle budget");
    check(std::abs(low.x+.26) < 1e-6 && std::abs(high.x-.26) < 1e-6 &&
          std::abs(low.z+.195) < 1e-6 && std::abs(high.z-.195) < 1e-6 &&
          std::abs(low.y) < 1e-6 && std::abs(high.y-.382) < 1e-6,
          "The assembled case fits its footprint from floor to nested lid handle");
}

static void check_new_visuals(const sim::AssetCatalog& catalog, const sim::Renderer& renderer) {
    sim::Map map{8,8,{},catalog.materials,"floor",{}};
    map.light.ambient = 1;
    map.light.directionals.front().intensity = 0;
    sim::CameraPose camera{{0,.21,1.5},{0,-1},{0,55,.04,12}};
    auto render = [&] { return renderer.render(std::make_shared<const sim::Map>(map),camera,{112,84}).channels; };

    auto asset = std::make_shared<sim::Asset>();
    auto part = catalog.objects.at("leather-ottoman")->visuals.front();
    part.offset.y = .02;
    part.material = "wall";
    part.shape = sim::Shape::box;
    asset->visuals.push_back(part);
    map.objects.push_back({"test",{{0,0},0},asset,{},{}});
    auto box = render();
    asset->visuals[0].shape = sim::Shape::cylinder;
    auto cylinder = render();
    asset->visuals[0].shape = sim::Shape::ellipsoid;
    auto ellipsoid = render();
    check(box != cylinder && ellipsoid != box && ellipsoid != cylinder,"Curved shapes have distinct silhouettes");
    asset->visuals[0].roll = .35;
    check(ellipsoid != render(),"A tilted part changes its silhouette");

    const auto& gltf = catalog.objects.at("tool-case");
    check_case(*gltf);
    camera = {{0,.20,.87},{0,-1},{0,38,.04,12}};
    map.objects[0].asset = gltf;
    auto textured = render();
    check(textured == render(),"Textured mesh renders deterministically");
    map.materials.at("case-label").texture = {};
    auto untextured = render();
    check(textured != untextured,"Mesh UVs sample the image material");
    map.objects[0].material = "room-carpet";
    auto overridden = render();
    check(untextured != overridden,"Material override applies to the mesh");
    map.objects[0].color = std::array<int,3>{205,33,87};
    check(overridden != render(),"Instance color overrides the selected material's base color");
    map.objects.clear();
    auto background = render();
    auto occluded = [&](int row) {
        const size_t i = (row*112+56)*3;
        return !std::equal(background.begin()+i,background.begin()+i+3,textured.begin()+i);
    };
    check(occluded(18) && !occluded(25) && occluded(55),
          "Center rays see the grip, sky through the opening, and the labeled bin");
}

static void check_textures_and_lights(const sim::AssetCatalog& catalog, const sim::Renderer& renderer) {
    sim::Map map{8,8,{},catalog.materials,"floor",{}};
    sim::CameraPose camera{{0,.25,1.8},{0,-1},{.45,60,.04,12}};
    auto render = [&] { return renderer.render(std::make_shared<const sim::Map>(map),camera,{96,72}).channels; };
    for (const char* name : {"room-carpet","walnut","brown-leather","bag-fabric","shipping-cardboard","blue-rug"}) {
        map.floor_material = name;
        auto pixels = render();
        auto& texture = map.materials.at(name).texture;
        ++texture.seed;
        check(pixels != render(),"Procedural textures respond to the seed");
        --texture.seed;
        check(pixels == render(),"Procedural textures reproduce the same pixels for the same seed");
    }

    map.floor_material = "room-carpet";
    map.objects.push_back({"carton",{{0,0},0},catalog.objects.at("taped-carton"),{},{}});
    auto carton = render();
    map.materials.at("shipping-cardboard").texture.print = false;
    auto no_print = render();
    map.materials.at("shipping-cardboard").texture.tape = false;
    check(carton != no_print && no_print != render(),"Cardboard print and tape change the visible pixels independently");

    sim::DirectionalLight key{{-.4,1,.2},.85,0,.8}, fill{{.7,1,.1},.6,.04,.45};
    map.light = {{key},.35};
    auto hard = render();
    map.light.directionals[0].shadow_softness = .14;
    auto soft = render();
    check(hard != soft,"Directional shadow softness changes the shadow");
    map.light.directionals.push_back(fill);
    auto two_lights = render();
    check(soft != two_lights,"A second directional light changes illumination");
    *map.light.ambient = .15;
    check(two_lights != render(),"Ambient light changes illumination");
}

class FlatRenderer final : public sim::Renderer {
public:
    std::string_view id() const override { return "test-flat"; }
    sim::LinearRgbImage render(const std::shared_ptr<const sim::Map>&, const sim::CameraPose&,
                               sim::ImageSize size) const override {
        return {size,std::vector<double>(static_cast<size_t>(size.width)*size.height*3,100.75)};
    }
};

static void check_render_caches(const char* showcase, const char* boxes,
                                const std::shared_ptr<const sim::AssetCatalog>& assets) {
    sim::World world(sim::read_json(showcase),assets);
    const auto serial = sim::make_renderer("software",1);
    const auto tiled = sim::make_renderer("software",4);
    const sim::ImageRequest request{193,107,.8};
    const auto cold_jpeg = [&](const sim::World& source, const sim::ImageRequest& image) {
        sim::World cold(source.configuration.document,assets);
        cold.pose = source.pose;
        return sim::render_jpeg(cold,*serial,image);
    };
    const auto original = sim::render_jpeg(world,*tiled,request);
    check(original == cold_jpeg(world,request),"JPEG bytes match with one and four workers");
    check(sim::render_rgb(world,*serial,request.width,request.height) ==
          sim::render_rgb(world,*tiled,request.width,request.height),"RGB bytes match with one and four workers");

    const auto before_configure = world.configuration;
    sim::command(world,"configure",{{"camera",{{"verticalFovDegrees",72}}}});
    check(world.configuration.map == before_configure.map &&
          world.configuration.camera_sampler == before_configure.camera_sampler,
          "Pending configure leaves the active caches alone");
    world.step();
    check(world.configuration.map != before_configure.map &&
          world.configuration.camera_sampler != before_configure.camera_sampler,
          "Applying a projection change replaces both cache keys");
    const auto projected = sim::render_jpeg(world,*tiled,request);
    check(projected != original && projected == cold_jpeg(world,request),"New projection matches a cold render");

    world.playing = false;
    const auto before_lens = world.configuration;
    sim::command(world,"configure",{{"camera",{{"barrelDistortion",.42},{"vignette",.65}}}});
    check(world.configuration.map != before_lens.map &&
          world.configuration.camera_sampler != before_lens.camera_sampler,
          "Applying a lens change replaces both cache keys");
    const auto warped = sim::render_jpeg(world,*tiled,request);
    check(warped != projected && warped == cold_jpeg(world,request),"New lens matches a cold render");

    const auto before_reload = world;
    const auto same_map = world.configuration.document;
    sim::command(world,"load-map",same_map);
    check(world.epoch != before_reload.epoch && world.configuration.map != before_reload.configuration.map &&
          world.configuration.camera_sampler != before_reload.configuration.camera_sampler,
          "Reloading an identical map replaces both cache keys");
    const auto unchanged = sim::render_jpeg(world,*tiled,request);
    check(unchanged == warped,"Reloading the same map reproduces its spawn image");

    auto relit = same_map;
    auto& direction = relit["map"]["light"]["directionals"][0]["direction"];
    direction = {{"x",.85},{"y",1},{"z",-.35}};
    sim::command(world,"load-map",relit);
    const auto new_light = sim::render_jpeg(world,*tiled,request);
    check(new_light != unchanged && new_light == cold_jpeg(world,request),
          "Reloading the same geometry with a new light direction rebuilds the shadow grid");

    sim::command(world,"load-map",sim::read_json(boxes));
    const auto new_map = sim::render_jpeg(world,*tiled,request);
    check(new_map != new_light && new_map == cold_jpeg(world,request),"Reloaded geometry matches a cold render");

    const sim::ImageRequest other_size{151,99,.8};
    const auto check_concurrent = [&](const sim::World& captured) {
        const auto expected_capture = sim::capture(captured,*serial,request).at("sensor");
        const auto expected_stream = sim::stream_frame(world,*serial,other_size,"test",0).at("sensor");
        auto capture = std::async(std::launch::async,[&] {
            return sim::capture(captured,*tiled,request);
        });
        const auto stream = sim::stream_frame(world,*tiled,other_size,"test",0);
        check(capture.get().at("sensor") == expected_capture && stream.at("sensor") == expected_stream,
              "Concurrent capture and stream match their own world state and dimensions");
    };
    check_concurrent(before_reload);
    check_concurrent(world);
    check(sim::render_jpeg(world,*tiled,request) == new_map,"Lens sizes can change and return to a previous size");
}

static void check_room(const char* path, const std::shared_ptr<const sim::AssetCatalog>& catalog,
                       const sim::Renderer& renderer) {
    sim::World room(sim::read_json(path), catalog);
    check(room.configuration.document.at("scenarioId") == "room-run6", "Room map keeps its scenario id");
    bool target = false;
    for (const auto& object : room.configuration.map->objects)
        if (object.id == "far-tall-block") target = true;
    check(target, "Room map names the chase target like chaser-depth-obstacles");
    check(!sim::render_jpeg(room, renderer, {96, 72, .8}).empty(), "Room map renders");
}

int main(int argc, char** argv) {
    try {
        check(argc==6,"Expected map, asset, showcase, and room paths");
        auto config = sim::read_json(argv[1]);
        check_invalid_assets(std::filesystem::path(argv[2])/"objects");
        auto assets = std::make_shared<const sim::AssetCatalog>(
            sim::load_asset_catalog(argv[2]));
        auto software = sim::make_renderer("software");
        check_assets(config,assets,*software);
        check_showcase(argv[3],argv[4],assets,*software);
        check_new_visuals(*assets,*software);
        check_textures_and_lights(*assets,*software);
        check_render_caches(argv[3],argv[4],assets);
        check_room(argv[5],assets,*software);

        auto shaded = config;
        shaded["map"]["light"] = {{"shadowStrength",0}};
        sim::World with_shadows(config,assets), without_shadows(shaded,assets);
        check(sim::render_rgb(with_shadows,*software,160,120) != sim::render_rgb(without_shadows,*software,160,120),
              "Map light controls shadows");

        FlatRenderer flat;
        auto rgb = sim::render_rgb(with_shadows,flat,161,121);
        check(rgb[0]==90 && rgb[(60*161+80)*3]==100,"Camera effects apply to any renderer's linear RGB");
        auto capture = sim::capture(with_shadows,flat,{161,121,.8});
        check(capture.at("sensor").at("image").at("rendererId")=="test-flat","Capture uses selected renderer ID");
        std::cout << "PASS: shapes, meshes, textures, overrides, showcase clearance, lighting, and camera pipeline\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
