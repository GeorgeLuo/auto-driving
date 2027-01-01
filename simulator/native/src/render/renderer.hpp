#pragma once
#include "core/image.hpp"
#include "scene/map.hpp"
#include <atomic>
#include <memory>
#include <optional>
#include <string_view>

namespace sim {
struct Projection {
    double pitch_down, vertical_fov_degrees, near, far;
    // Backends render the core/overscan.hpp lattice for the sensor's radial filter.
    double barrel_distortion = 0;
    // A positive value selects an equidistant lens that spans this field across
    // the image width. It replaces the vertical field and the radial term.
    double fisheye_fov_degrees = 0;
    // Trace the lens exactly and average light over each pixel's area. The
    // channels then hold linear light with 1 as reference white.
    bool photographic = false;
    bool original_surfaces = false;

    void set_rendering(Rendering mode) {
        photographic = sim::photographic(mode);
        original_surfaces = mode == Rendering::picar_v1;
    }
};

struct CameraPose {
    Vec3 position;
    Vec direction;
    Projection projection;
};

class Renderer {
public:
    virtual ~Renderer() = default;
    virtual std::string_view id() const = 0;
    // Capture and streaming can call this concurrently with immutable maps.
    virtual LinearRgbImage render(const std::shared_ptr<const Map>& scene, const CameraPose& camera,
                                  ImageSize size) const = 0;

    // Optional early exit for a superseded display only. Captures, datasets
    // and streams always call render() and require a complete image.
    virtual std::optional<LinearRgbImage> render_preview(const std::shared_ptr<const Map>& scene,
        const CameraPose& camera, ImageSize size, const std::atomic_bool&) const {
        return render(scene,camera,size);
    }
};
}
