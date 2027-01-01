#pragma once
#include "core/image.hpp"
#include "render/renderer.hpp"
#include "render/software/photo_stage.hpp"
#include "render/software/tile_pool.hpp"
#include <atomic>

namespace sim::software {
// Linear light through the lens, with surface relief, occlusion, bounced
// light, soft shadows and reflections. The result depends on its arguments
// only, so tiles can finish in any order. Empty when obsolete is set.
std::optional<LinearRgbImage> photograph(const Map& scene, const std::vector<RenderPart>& parts,
    const std::vector<Bounds>& bounds, const Bvh& bvh, const RayGrid* eye, const PhotoStage& stage,
    const CameraPose& camera, ImageSize size, TilePool& tiles, const std::atomic_bool& obsolete);
}
