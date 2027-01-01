#include "scene/asset_loader.hpp"
#include "scene/asset_json.hpp"
#include "scene/material.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim {
namespace {
VisualPart read_part(const Json& json) {
    require_keys(json,{"type","x","y","z","width","depth","height","rotationRadians",
                       "pitchRadians","rollRadians","material","edgeRadius"});
    static const std::unordered_map<std::string,Shape> shapes{
        {"box",Shape::box}, {"cylinder",Shape::cylinder}, {"ellipsoid",Shape::ellipsoid},
        {"strip",Shape::strip},
    };
    auto type = json.at("type").get<std::string>();
    auto shape = shapes.find(type);
    if (shape == shapes.end()) throw std::invalid_argument("Unknown visual part type: " + type);
    VisualPart part;
    part.shape = shape->second;
    part.offset = {number(json,"x",-1000,1000),number(json,"y",-1000,1000),number(json,"z",-1000,1000)};
    part.width = number(json,"width",.001,2000);
    part.depth = number(json,"depth",.001,2000);
    part.height = number(json,"height",.001,1000);
    part.rotation = number(json,"rotationRadians",-2*pi,2*pi);
    if (json.contains("pitchRadians")) part.pitch = number(json,"pitchRadians",-2*pi,2*pi);
    if (json.contains("rollRadians")) part.roll = number(json,"rollRadians",-2*pi,2*pi);
    if (json.contains("edgeRadius")) {
        if (part.shape != Shape::box) throw std::invalid_argument("Expected a box for edgeRadius");
        part.edge_radius = number(json,"edgeRadius",0,.5*std::min({part.width,part.height,part.depth}));
    }
    part.material = json.at("material").get<std::string>();
    return part;
}

// Derive the rigid pieces once, in asset coordinates. Offsets in visual JSON
// are the center of the bottom face, before roll, pitch and finally yaw.
void add_solid(Asset& asset, const VisualPart& part) {
    const auto& base = part.offset;
    const double c = std::cos(part.rotation), s = std::sin(part.rotation);
    auto add = [&](Vec offset, CollisionBox shape, double bottom, double top) {
        Vec p = rotate(offset,c,s);
        asset.solids.push_back({{{base.x+p.x,base.z+p.z},part.rotation},shape,base.y+bottom,base.y+top});
    };
    const bool upright = part.pitch == 0 && part.roll == 0;
    if (upright && (part.shape == Shape::box || part.shape == Shape::strip)) {
        add({},{part.width,part.depth},0,part.height);
        return;
    }
    const bool sphere = part.shape == Shape::ellipsoid && part.width == part.depth && part.width == part.height;
    if (part.shape != Shape::cylinder && !sphere)
        throw std::invalid_argument("Expected an upright box or strip, cylinder or sphere for collision");

    if (upright && part.width == part.depth) {
        add({},{part.width,part.depth,true},0,part.height);
        return;
    }
    if (upright) {
        // Cover each half of an elliptic foot by a circle through its tip and
        // its two minor-axis endpoints. Squared distance on that half ellipse
        // is convex in the major coordinate, so these endpoints suffice.
        const double a = std::min(part.width,part.depth)/2, b = std::max(part.width,part.depth)/2;
        const double shift = (b*b-a*a)/(2*b);
        const double diameter = 2*(b-shift);
        for (double d : {-shift,shift}) {
            Vec offset = part.width > part.depth ? Vec{d,0} : Vec{0,d};
            add(offset,{diameter,diameter,true},0,part.height);
        }
        return;
    }

    // The axis is the rotated local +Y vector, before yaw.
    const double cp = std::cos(part.pitch), cr = std::cos(part.roll);
    const Vec axis{-std::sin(part.roll),cr*std::sin(part.pitch)};
    // Face-mounted drivers have a horizontal axis. Use the full projected
    // rectangle, accounting for small rounding errors in the authored pitch.
    if (!sphere && part.roll == 0 && std::abs(cp) < 1e-6) {
        double dz = part.height*axis.z, dy = part.height*cp;
        double pad = std::abs(axis.z)*part.depth/2;
        add({0,dz/2},{part.width,std::abs(dz)+std::abs(cp)*part.depth},
            std::min(0.,dy)-pad,std::max(0.,dy)+pad);
        return;
    }
    const double lean = std::hypot(axis.x,axis.z);
    if (sphere || part.width != part.depth || cp*cr <= 0 || lean > .25)
        throw std::invalid_argument("Expected a near-vertical round support for tilted collision");
    // A low vehicle only encounters the lower sections of a splayed leg.
    const double travel = lean*part.height;
    const int count = std::max(1,int(std::ceil(travel/.005)));
    if (count > 64) throw std::invalid_argument("Excessive collision support length");
    // Each slice fits inside a vertical cylinder padded by at most .0025 U
    // in radius. The slanted caps also extend vertically by r*sin(tilt).
    const double diameter = part.width+travel/count;
    const double pad = part.width*lean/2, rise = cp*cr*part.height/count;
    for (int i=0;i<count;++i) {
        double t = (i+.5)*part.height/count;
        add({t*axis.x,t*axis.z},{diameter,diameter,true},i*rise-pad,(i+1)*rise+pad);
    }
}

Finish read_finish(const std::string& name) {
    static const std::unordered_map<std::string,Finish> finishes{
        {"cardboard",Finish::cardboard}, {"concrete",Finish::concrete}, {"paint",Finish::paint},
        {"metal",Finish::metal}, {"plastic",Finish::plastic}, {"laminate",Finish::laminate},
        {"quilt",Finish::quilt}, {"leaf",Finish::leaf}, {"pages",Finish::pages}};
    const auto found = finishes.find(name);
    if (found == finishes.end()) throw std::invalid_argument("Unknown material finish: "+name);
    return found->second;
}

std::vector<size_t> read_indices(const Json& json, size_t count, const std::string& purpose) {
    if (!json.is_array() || json.empty()) throw std::invalid_argument("Expected "+purpose+" part indices");
    std::vector<size_t> indices;
    for (const auto& value : json) {
        if (!value.is_number_unsigned() || value >= count || (!indices.empty() && value <= indices.back()))
            throw std::invalid_argument("Expected increasing "+purpose+" part indices in range");
        indices.push_back(value.get<size_t>());
    }
    return indices;
}

void read_solids(Asset& asset, const Json& collision) {
    require_keys(collision,{"type","indices"});
    const auto indices = collision.find("indices");
    if (indices == collision.end()) throw std::invalid_argument("Expected collision part indices");
    for (size_t index : read_indices(*indices,asset.visuals.size(),"collision")) add_solid(asset,asset.visuals[index]);
}
}

std::optional<CollisionBox> read_collision(const Json& json) {
    if (json.is_null()) return std::nullopt;
    // A centered round footprint has exactly {"type":"circle","diameter":D}.
    if (json.contains("type") && json.at("type") == "circle") {
        require_keys(json,{"type","diameter"});
        double diameter = number(json,"diameter",.001,2000);
        return CollisionBox{diameter,diameter,true};
    }
    require_keys(json,{"type","width","depth"});
    if (json.at("type") != "box") throw std::invalid_argument("Unknown collision shape type");
    return CollisionBox{number(json,"width",.001,2000),number(json,"depth",.001,2000)};
}

bool JsonAssetLoader::supports(const std::filesystem::path& source) const {
    return source.extension() == ".json";
}

Asset JsonAssetLoader::load(const std::filesystem::path& source) const {
    const auto json = read_json(source);
    require_keys(json,{"visuals","details","replaces","collision"});
    if (!json.at("visuals").is_array()) throw std::invalid_argument("Expected an array of visual parts");
    Asset asset;
    for (const auto& part : json.at("visuals")) asset.visuals.push_back(read_part(part));
    if (json.contains("details")) {
        if (!json.at("details").is_array()) throw std::invalid_argument("Expected an array of detail parts");
        for (const auto& part : json.at("details")) asset.details.push_back(read_part(part));
    }
    if (json.contains("replaces")) {
        if (asset.details.empty()) throw std::invalid_argument("Expected details for replaced parts");
        asset.replaced = read_indices(json.at("replaces"),asset.visuals.size(),"replaced");
    }
    const auto& collision = json.at("collision");
    if (collision.contains("type") && collision.at("type") == "parts") read_solids(asset,collision);
    else asset.collision = read_collision(collision);
    return asset;
}

AssetCatalog load_asset_catalog(const std::filesystem::path& directory) {
    const JsonAssetLoader json_loader;
    const GltfAssetLoader gltf_loader;
    const std::array<const AssetLoader*,2> loaders{&json_loader,&gltf_loader};
    AssetCatalog catalog;
    const auto materials = read_json(directory/"materials.json");
    if (!materials.is_object()) throw std::invalid_argument("Expected named materials");
    for (const auto& [name,json] : materials.items()) {
        require_keys(json,{"baseColor","texture","specular","emission","finish","gloss"});
        Material material{rgb_color(json.at("baseColor")),read_texture(json.at("texture"),directory)};
        if (json.contains("specular")) material.specular = number(json,"specular",0,1);
        if (json.contains("emission")) material.emission = number(json,"emission",0,4);
        if (json.contains("gloss")) material.gloss = number(json,"gloss",0,1);
        if (json.contains("finish")) material.finish = read_finish(json.at("finish").get<std::string>());
        catalog.materials.emplace(name,std::move(material));
    }
    for (const auto* name : {"floor","obstacle","wall","sky"})
        if (!catalog.materials.count(name))
            throw std::invalid_argument("Missing material: " + std::string(name));

    for (const auto& entry : std::filesystem::directory_iterator(directory/"objects")) {
        if (!entry.is_regular_file()) continue;
        const auto& source = entry.path();
        for (const auto* loader : loaders) {
            if (!loader->supports(source)) continue;
            try {
                auto asset = loader->load(source);
                for (const auto* parts : {&asset.visuals,&asset.details})
                    for (const auto& part : *parts)
                        if (!part.embedded_material && !catalog.materials.count(part.material))
                            throw std::invalid_argument("Unknown material: " + part.material);
                if (!catalog.objects.emplace(source.stem().string(),std::make_shared<const Asset>(std::move(asset))).second)
                    throw std::invalid_argument("Duplicate asset name: " + source.stem().string());
            } catch (const std::exception& error) {
                throw std::invalid_argument(source.string() + ": " + error.what());
            }
            break;
        }
    }
    return catalog;
}
}
