#include "scene/map_loader.hpp"
#include "scene/material.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim {
namespace {
void add_obstacles(Map& map, const Json& obstacles) {
    if (!obstacles.is_array() || obstacles.size() > 1000)
        throw std::invalid_argument("Expected at most 1000 obstacles");
    for (const auto& b : obstacles) {
        require_keys(b,{"id","x","z","width","depth","height","rotationRadians","boundary"});
        auto id = b.at("id").get<std::string>();
        bool boundary = b.at("boundary").get<bool>();
        double x = number(b,"x",-1000,1000), z = number(b,"z",-1000,1000);
        double width = number(b,"width",.001,2000), depth = number(b,"depth",.001,2000);
        double height = number(b,"height",.001,1000), rotation = number(b,"rotationRadians",-2*pi,2*pi);
        auto asset = std::make_shared<Asset>();
        VisualPart part;
        part.width = width;
        part.depth = depth;
        part.height = height;
        part.material = boundary ? "wall" : "obstacle";
        asset->visuals.push_back(std::move(part));
        // Boundary marks the wall finish. Its visible thickness is solid
        // independently of the geometric limit at the edge of the map.
        asset->collision = CollisionBox{width,depth};
        asset->collision_band = {0,height};
        map.objects.push_back({std::move(id),{{x,z},rotation},std::move(asset),{},{}});
    }
}

// Historical centered footprints extend upwards indefinitely. A floor
// object with that convention would be pinned by a ceiling. Bound its
// height once from the visual parts in their rolled and pitched poses.
double motion_top(const Asset& asset) {
    double declared = asset.collision_band.top;
    if (!asset.collision || std::isfinite(declared)) return declared;
    double top = 0;
    auto include = [&](const VisualPart& part) {
        double cp = std::cos(part.pitch);
        double x = cp*std::sin(part.roll), y = cp*std::cos(part.roll), z = -std::sin(part.pitch);
        if (part.mesh) {
            for (auto p : part.mesh->positions)
                top = std::max(top,part.offset.y+x*p.x+y*p.y+z*p.z);
        } else {
            double rise = std::abs(x)*part.width/2+std::max(0.,y)*part.height+std::abs(z)*part.depth/2;
            top = std::max(top,part.offset.y+rise);
        }
    };
    for (const auto& part : asset.visuals) include(part);
    for (const auto& part : asset.details) include(part);
    return top > asset.collision_band.bottom ? top : declared;
}

void add_instances(Map& map, const Json& instances, const AssetCatalog& assets) {
    if (!instances.is_array() || instances.size() > 1000-map.objects.size())
        throw std::invalid_argument("Expected at most 1000 map objects");
    size_t movable = 0;
    for (const auto& instance : instances) {
        require_keys(instance,{"id","asset","x","z","rotationRadians","material","color","motion"});
        auto name = instance.at("asset").get<std::string>();
        auto asset = assets.objects.find(name);
        if (asset == assets.objects.end()) throw std::invalid_argument("Unknown asset: " + name);
        ObjectInstance object{
            instance.at("id").get<std::string>(),
            {{number(instance,"x",-1000,1000),number(instance,"z",-1000,1000)},
             number(instance,"rotationRadians",-2*pi,2*pi)},
            asset->second,{},{},
        };
        if (instance.contains("material")) {
            object.material = instance.at("material").get<std::string>();
            if (!map.materials.count(*object.material))
                throw std::invalid_argument("Unknown instance material: " + *object.material);
        }
        if (instance.contains("color")) object.color = rgb_color(instance.at("color"));
        if (instance.contains("motion")) {
            const auto& motion = instance.at("motion");
            require_keys(motion,{"massKg","friction"});
            const auto& shape = *object.asset;
            size_t count = shape.solids.size()+shape.collision.has_value();
            if (++movable > 32) throw std::invalid_argument("Expected at most 32 movable objects");
            // Count generated slices too. A splayed three-leg stool uses 19.
            if (count == 0 || count > 32)
                throw std::invalid_argument("Expected 1 to 32 collision solids for movable object " + object.id);
            object.motion = MotionProfile{number(motion,"massKg",.02,50),number(motion,"friction",.05,1.5),
                                          object.pose.position,motion_top(shape)};
        }
        map.objects.push_back(std::move(object));
    }
}

DirectionalLight read_directional(const Json& json) {
    DirectionalLight light;
    if (json.contains("direction")) {
        const auto& direction = json.at("direction");
        require_keys(direction,{"x","y","z"});
        light.direction = {number(direction,"x",-1000,1000),number(direction,"y",.001,1000),
                           number(direction,"z",-1000,1000)};
    }
    if (json.contains("shadowStrength")) light.shadow_strength = number(json,"shadowStrength",0,1);
    if (json.contains("shadowSoftness")) light.shadow_softness = number(json,"shadowSoftness",0,1);
    if (json.contains("intensity")) light.intensity = number(json,"intensity",0,4);
    return light;
}

PointLight read_point(const Json& json) {
    require_keys(json,{"position","color","range","intensity","shadowStrength","shadowSoftness"});
    const auto& p = json.at("position");
    require_keys(p,{"x","y","z"});
    PointLight light;
    light.position = {number(p,"x",-1000,1000),number(p,"y",0,1000),number(p,"z",-1000,1000)};
    if (json.contains("color")) light.color = rgb_color(json.at("color"));
    if (json.contains("intensity")) light.intensity = number(json,"intensity",0,16);
    if (json.contains("range")) light.range = number(json,"range",.01,100);
    if (json.contains("shadowStrength")) light.shadow_strength = number(json,"shadowStrength",0,1);
    if (json.contains("shadowSoftness")) light.shadow_softness = number(json,"shadowSoftness",0,1);
    return light;
}

Lighting read_lighting(const Json& json) {
    const double lux = json.contains("lux") ? number(json,"lux",1,100000) : Lighting{}.lux;
    if (!json.contains("directionals") && !json.contains("ambient") &&
        !json.contains("points") && !json.contains("contactStrength")) {
        require_keys(json,{"direction","shadowStrength","shadowSoftness","lux"});
        Lighting lighting{{read_directional(json)},std::nullopt};
        lighting.lux = lux;
        return lighting;
    }
    require_keys(json,{"ambient","directionals","points","contactStrength","lux"});
    Lighting lighting;
    lighting.lux = lux;
    lighting.ambient = json.contains("ambient") ? number(json,"ambient",0,4) : .4;
    if (json.contains("directionals")) {
        const auto& lights = json.at("directionals");
        if (!lights.is_array() || lights.empty() || lights.size() > 8)
            throw std::invalid_argument("Expected 1 to 8 directional lights");
        lighting.directionals.clear();
        for (const auto& light : lights) {
            require_keys(light,{"direction","shadowStrength","shadowSoftness","intensity"});
            lighting.directionals.push_back(read_directional(light));
        }
    }
    if (json.contains("contactStrength"))
        lighting.contact_strength = number(json,"contactStrength",0,1);
    if (json.contains("points")) {
        const auto& lights = json.at("points");
        if (!lights.is_array() || lights.size() > 8)
            throw std::invalid_argument("Expected up to 8 point lights");
        for (const auto& light : lights) lighting.points.push_back(read_point(light));
    }
    return lighting;
}
}

Map load_map(const Json& json, const AssetCatalog& assets) {
    require_keys(json,{"columns","rows","obstacles","instances","light","floorMaterial"});
    Map map{number(json,"columns",1,1000),number(json,"rows",1,1000),{},assets.materials,"floor",{}};
    if (json.contains("obstacles") || !json.contains("instances")) add_obstacles(map,json.at("obstacles"));
    if (json.contains("instances")) add_instances(map,json.at("instances"),assets);
    if (json.contains("light")) map.light = read_lighting(json.at("light"));
    if (json.contains("floorMaterial")) map.floor_material = json.at("floorMaterial").get<std::string>();
    if (!map.materials.count(map.floor_material))
        throw std::invalid_argument("Unknown floor material: " + map.floor_material);
    return map;
}

void apply_legacy_materials(Map& map, const Json& materials) {
    require_keys(materials,{"floor","obstacle","wall","seed","textureScale"});
    for (const auto* key : {"floor","obstacle","wall"})
        map.materials.at(key).base_color = rgb_color(materials.at(key));
    if (!materials.at("seed").is_number_unsigned()) throw std::invalid_argument("seed must be unsigned");
    auto seed = static_cast<uint32_t>(number(materials,"seed",0,4294967295.0));
    double scale = number(materials,"textureScale",.01,100);
    for (const auto* key : {"floor","obstacle"}) {
        auto& texture = map.materials.at(key).texture;
        texture.seed = seed;
        texture.scale = scale;
    }
}

void set_floor_texture(Map& map, TextureKind kind) {
    const auto& floor = map.materials.at("floor");
    Material material{floor.base_color,{}};
    if (kind == TextureKind::floorboards) material.base_color = {186,131,84};
    if (kind == TextureKind::carpet) material.base_color = {128,143,153};
    material.texture.kind = kind;
    material.texture.seed = floor.texture.seed;
    material.texture.scale = floor.texture.scale*(kind == TextureKind::carpet ? .26 : 1.);
    // An instance can use the original floor material too. Override only the plane.
    map.floor_material = "fidelity-floor";
    while (map.materials.count(map.floor_material)) map.floor_material += '-';
    map.materials.emplace(map.floor_material,std::move(material));
}

void add_raised_floor(Map& map, Vec spawn, double heading) {
    double scale = std::min({1.,map.columns/5,map.rows/5});
    Vec center{spawn.x+.75*scale*std::cos(heading),spawn.z+.75*scale*std::sin(heading)};
    RaisedFloor floor{{center,-pi/2-heading},.40*scale,.20*scale,.06*scale};
    map.raised_floor = floor;

    // Inlaid safety stripe. All rings lie on the same four sloping planes.
    TriangleMesh rubber, stripe;
    auto ring = [&](TriangleMesh& mesh, double t) {
        double r = floor.half_extent-t*floor.bevel;
        for (Vec p : {Vec{-r,-r},{r,-r},{r,r},{-r,r}}) {
            mesh.positions.push_back({p.x,t*floor.height,p.z});
            mesh.uv.push_back({p.x,p.z});
        }
    };
    auto band = [&](TriangleMesh& mesh, double from, double to) {
        auto first = uint32_t(mesh.positions.size());
        ring(mesh,from);
        ring(mesh,to);
        for (uint32_t i=0;i<4;++i) {
            auto a = first+i, b = first+(i+1)%4;
            mesh.triangles.push_back({a,a+4,b+4});
            mesh.triangles.push_back({a,b+4,b});
        }
    };
    band(rubber,0,.18);
    band(stripe,.18,.40);
    band(rubber,.40,1);
    auto top = uint32_t(rubber.positions.size()-4);
    rubber.triangles.push_back({top,top+2,top+1});
    rubber.triangles.push_back({top,top+3,top+2});

    auto asset = std::make_shared<Asset>();
    auto surface = [&](TriangleMesh mesh, std::array<int,3> color) {
        VisualPart part;
        part.shape = Shape::mesh;
        part.mesh = std::make_shared<const TriangleMesh>(std::move(mesh));
        part.embedded_material = Material{color,{}};
        auto& texture = part.embedded_material->texture;
        texture.kind = TextureKind::grain;
        texture.seed = map.materials.at("floor").texture.seed;
        texture.scale = .45;
        asset->visuals.push_back(std::move(part));
    };
    surface(std::move(rubber),{64,72,77});
    surface(std::move(stripe),{241,180,48});
    // No collision box. The vehicle follows the surface, retaining its swept
    // collision tests against all pre-existing objects.
    map.objects.push_back({"raised-floor",floor.pose,std::move(asset),{},{}});
}
}
