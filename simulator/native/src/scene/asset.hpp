#pragma once
#include "core/math.hpp"
#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sim {
enum class TextureKind { none, grain, carpet, cardboard, leather, wood, fabric, patterned_rug, image, floorboards, oak, brick, plaster, kilim };
enum class TextureWrap { repeat, clamp, mirror };

struct TextureImage {
    int width, height;
    std::vector<uint8_t> rgb;
};

struct Texture {
    TextureKind kind = TextureKind::none;
    uint32_t seed = 0;
    double scale = 1;
    double strength = 1;
    bool print = false, tape = false;
    std::shared_ptr<const TextureImage> image;
    TextureWrap wrap_u = TextureWrap::repeat, wrap_v = TextureWrap::repeat;
};

// Construction that only a photographic image resolves. Automatic follows
// the texture kind.
enum class Finish { automatic, cardboard, concrete, paint, metal, plastic, laminate, quilt, leaf, pages };

struct Material {
    std::array<int,3> base_color;
    Texture texture;
    double specular = 0, emission = 0;
    Finish finish = Finish::automatic;
    double gloss = -1; // Photographic mirror share, or negative for a default.
};

struct UV { double u = 0, v = 0; };

struct TriangleMesh {
    std::vector<Vec3> positions;
    std::vector<UV> uv;
    std::vector<std::array<uint32_t,3>> triangles;
};

enum class Shape { box, cylinder, ellipsoid, strip, mesh };

struct VisualPart {
    Vec3 offset;
    double width = 0, depth = 0, height = 0, rotation = 0;
    std::string material;
    Shape shape = Shape::box;
    double pitch = 0, roll = 0;
    std::shared_ptr<const TriangleMesh> mesh;
    std::optional<Material> embedded_material;
    double edge_radius = 0; // Box normal bevel in world units.
};

struct CollisionBox {
    double width, depth;
    bool circular = false; // For a circle both extents equal the diameter.
};

struct VerticalBand {
    double bottom, top;
};

struct Solid {
    Pose2 pose;
    CollisionBox shape;
    double bottom, top;
};

// Tangency alone has no vertical overlap.
inline bool intersects(const Solid& solid, VerticalBand band) {
    return band.bottom < band.top && solid.bottom < solid.top &&
           solid.bottom < band.top && band.bottom < solid.top;
}

struct Asset {
    std::vector<VisualPart> visuals;
    // Construction parts for photographic images. They add no collision and
    // stay within reach of the solids they belong to. Some redraw a simple
    // visual part, which those images then leave out.
    std::vector<VisualPart> details{};
    std::vector<size_t> replaced{}; // increasing indices into visuals
    // A legacy centered footprint or a collection of asset-local prisms.
    std::optional<CollisionBox> collision;
    VerticalBand collision_band{0,std::numeric_limits<double>::infinity()};
    std::vector<Solid> solids{};
};

using Materials = std::unordered_map<std::string,Material>;

struct AssetCatalog {
    Materials materials;
    std::unordered_map<std::string,std::shared_ptr<const Asset>> objects;
};
}
