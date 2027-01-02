#include "lab/survey.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace sim::lab {
namespace {
constexpr double infinity = std::numeric_limits<double>::infinity();

double boundary(double position, double direction, double half) {
    if (direction == 0) return infinity;
    return (std::copysign(half, direction) - position) / direction;
}

}

double ray_entry(Vec origin, Vec direction, const CollisionBox& box, double pad) {
    if (box.circular) {
        double radius = box.width/2+pad;
        double across = std::abs(origin.x*direction.z - origin.z*direction.x);
        if (across > radius + 1e-12) return infinity;
        double along = -origin.x*direction.x - origin.z*direction.z;
        double half = across >= radius-1e-12 ? 0 : std::sqrt(radius*radius-across*across);
        return along+half < 0 ? infinity : std::max(0.,along-half);
    }
    double near = 0, far = infinity;
    auto clip = [&](double position, double delta, double half) {
        if (std::abs(delta) < 1e-12) return std::abs(position) <= half;
        double a = (-half - position) / delta;
        double b = (half - position) / delta;
        near = std::max(near, std::min(a, b));
        far = std::min(far, std::max(a, b));
        return near <= far;
    };
    if (!clip(origin.x, direction.x, box.width / 2+pad) ||
        !clip(origin.z, direction.z, box.depth / 2+pad)) return infinity;
    return near;
}

namespace {
void sample(const Map& map, Vec origin, Vec forward, VerticalBand band, std::vector<Survey::Ray>& fan) {
    std::array<Vec, Survey::ray_count> directions;
    std::array<double, Survey::ray_count> distances;
    for (int i = 0; i < Survey::ray_count; ++i) {
        double angle = Survey::fov * (double(i) / (Survey::ray_count - 1) - .5);
        Vec d = rotate(forward, std::cos(angle), -std::sin(angle));
        directions[i] = d;
        distances[i] = std::min(boundary(origin.x, d.x, map.columns / 2),
                                boundary(origin.z, d.z, map.rows / 2));
    }
    for_each_solid(map,[&](const ObjectInstance&, const Solid& solid) {
        if (!intersects(solid,band)) return;
        const auto& pose = solid.pose;
        const auto& shape = solid.shape;
        Vec offset{origin.x - pose.position.x, origin.z - pose.position.z};
        const double reach = Survey::range + (shape.circular ? shape.width : shape.width + shape.depth) / 2;
        if (offset.x*offset.x + offset.z*offset.z > reach*reach) return;
        const double c = shape.circular ? 1 : std::cos(pose.rotation);
        const double s = shape.circular ? 0 : -std::sin(pose.rotation);
        Vec local = rotate(offset,c,s);
        for (int i = 0; i < Survey::ray_count; ++i) {
            Vec d = rotate(directions[i], c, s);
            distances[i] = std::min(distances[i], ray_entry(local, d, shape));
        }
    });
    fan.resize(Survey::ray_count);
    for (int i = 0; i < Survey::ray_count; ++i) {
        double length = std::min(distances[i], Survey::range);
        fan[i] = {{origin.x + directions[i].x * length, origin.z + directions[i].z * length},
                  distances[i] <= Survey::range};
    }
}

int index(double position) {
    // Intersecting a wall exactly on a grid line can round a few ulps low.
    return static_cast<int>(std::floor(position / Survey::resolution + 1e-12)) + Survey::side / 2;
}

bool inside(int column, int row) {
    return column >= 0 && column < Survey::side && row >= 0 && row < Survey::side;
}

// Grid crossings along one axis, measured in fractions of the observed segment.
struct Axis {
    int cell, step;
    double next = infinity, stride = infinity;

    Axis(double start, double end) : cell(index(start)), step(end > start ? 1 : -1) {
        if (start == end) return;
        double edge = (cell + (step > 0) - Survey::side / 2) * Survey::resolution;
        next = std::max(0.0, (edge - start) / (end - start));
        stride = Survey::resolution / std::abs(end - start);
    }

    void advance() {
        cell += step;
        next += stride;
    }
};
}

void Survey::observe(const Map& map, VehiclePose pose) {
    observe(map,pose,{0,body_shell_height});
}

void Survey::observe(const Map& map, VehiclePose pose, VerticalBand band, bool refresh_hits) {
    if (!(band.bottom < band.top)) return;
    double norm = std::hypot(pose.direction.x, pose.direction.z);
    if (!(norm > 0 && std::isfinite(norm) && std::abs(pose.position.x) <= map.columns / 2 &&
          std::abs(pose.position.z) <= map.rows / 2)) return;
    origin_ = pose.position;
    sample(map, origin_, {pose.direction.x / norm, pose.direction.z / norm}, band, fan_);
    // A return wins over free rays in the same cell. Clear older hits
    // only along observed segments, without invalidating an unchanged grid.
    Returns current;
    for (const Ray& ray : fan_) if (ray.hit) {
        int x = index(ray.end.x), z = index(ray.end.z);
        if (!inside(x,z)) continue;
        if (refresh_hits) current[z*side+x] = true;
        mark(x,z,Cell::hit);
    }
    for (const Ray& ray : fan_) integrate(ray,refresh_hits ? &current : nullptr);
}

void Survey::integrate(const Ray& ray, const Returns* current) {
    Axis x(origin_.x, ray.end.x), z(origin_.z, ray.end.z);
    // Only positive-length crossings are evidence. Skip roundoff at corners
    // and never step past a return to complete a cell or fill between rays.
    double t = 0;
    while (t < 1) {
        double next = std::min({x.next, z.next, 1.0});
        if (next > t + 1e-12 && inside(x.cell,z.cell)) {
            int cell = z.cell*side+x.cell;
            if (cells_[cell] != Cell::hit || (current && !(*current)[cell]))
                mark(x.cell,z.cell,Cell::free);
        }
        if (x.next == next) x.advance();
        if (z.next == next) z.advance();
        t = next;
    }
}

void Survey::mark(int column, int row, Cell value) {
    if (!inside(column, row)) return;
    Cell& current = cells_[row * side + column];
    if (current == value) return;
    if (current == Cell::free) --free_count_;
    if (value == Cell::free) ++free_count_;
    current = value;
    ++revision_;
}

Vec Survey::center(int column, int row) {
    return {(column + .5 - side / 2) * resolution, (row + .5 - side / 2) * resolution};
}

Survey::Cell Survey::cell(Vec position) const {
    if (!(position.x >= -extent && position.x < extent &&
          position.z >= -extent && position.z < extent)) return Cell::unknown;
    int column = index(position.x), row = index(position.z);
    return inside(column, row) ? cells_[row * side + column] : Cell::unknown;
}

void Survey::reset() {
    ++revision_;
    cells_.fill(Cell::unknown);
    free_count_ = 0;
    origin_ = {};
    fan_.clear();
}
}
