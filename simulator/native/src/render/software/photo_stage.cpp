#include "render/software/photo_stage.hpp"
#include "core/light.hpp"

namespace sim::software {
namespace {
constexpr float least = .045f; // apparent size below which a blocker does not count
constexpr float farthest = 5.5f; // beyond this distance a blocker is part of the room
constexpr float fading = 2;

float ease(float t) { t = std::clamp(t,0.f,1.f); return t*t*(3-2*t); }

// The corners that outline a box from each of the 26 regions around it.
struct Outline { int count = 0; std::array<unsigned char,6> corner{}; };
std::array<Outline,27> outlines() {
    std::array<Outline,27> result{};
    for (int code=0;code<27;++code) {
        bool edge[8][8]{};
        const int region[3]{code%3,code/3%3,code/9};
        for (int a=0;a<3;++a) {
            if (region[a] == 1) continue;
            const int u = 1<<((a+1)%3), v = 1<<((a+2)%3), base = region[a] == 2 ? 1<<a : 0;
            int loop[4]{base,base+u,base+u+v,base+v};
            if (region[a] == 0) std::swap(loop[1],loop[3]);
            for (int i=0;i<4;++i) edge[loop[i]][loop[(i+1)%4]] = true;
        }
        int from[8], start = -1;
        for (int i=0;i<8;++i) {
            from[i] = -1;
            for (int j=0;j<8;++j) if (edge[i][j] && !edge[j][i]) { from[i] = j; start = i; }
        }
        auto& outline = result[code];
        for (int at=start;start >= 0;) {
            outline.corner[outline.count++] = static_cast<unsigned char>(at);
            at = from[at];
            if (at == start) break;
        }
    }
    return result;
}

// Cosine weighted share of the hemisphere that a box covers. Lambert's
// formula over its outline, clipped at the horizon of the surface.
// A round part turns its box to face the point, so no corner sticks out.
float cover(const PhotoStage::Blocker& box, Vec3 point, Vec3 normal) {
    static const auto shapes = outlines();
    const Vec3 offset = point-box.center;
    float p[3], n[3];
    int code = 0;
    for (int a=0;a<3;++a) {
        p[a] = float(dot(offset,box.axis[a]));
        n[a] = float(dot(normal,box.axis[a]));
    }
    float half[3]{box.half[0],box.half[1],box.half[2]};
    if (const float away = std::sqrt(p[0]*p[0]+p[2]*p[2]); box.round && away > 1e-5f) {
        const float x = p[0]/away, z = p[2]/away, ahead = n[0]*x+n[2]*z, a = half[0]*half[0], b = half[2]*half[2];
        n[2] = n[2]*x-n[0]*z;
        n[0] = ahead;
        p[0] = away;
        p[2] = 0;
        half[0] = std::sqrt(a*x*x+b*z*z);
        half[2] = std::sqrt(a*z*z+b*x*x);
    }
    for (int a=0,place=1;a<3;++a,place*=3) code += place*(p[a] < -half[a] ? 0 : p[a] > half[a] ? 2 : 1);
    const auto& outline = shapes[code];
    if (!outline.count) return 0;
    float edge[6][3], height[6], highest = 0;
    for (int i=0;i<outline.count;++i) {
        height[i] = 0;
        for (int a=0;a<3;++a) {
            edge[i][a] = (outline.corner[i]>>a&1 ? half[a] : -half[a])-p[a];
            height[i] += edge[i][a]*n[a];
        }
        highest = std::max(highest,height[i]);
    }
    if (highest <= 0) return 0;
    float corner[8][3];
    int count = 0;
    auto add = [&](const float* from, const float* to, float t) {
        float* v = corner[count++];
        for (int a=0;a<3;++a) v[a] = from[a]+t*(to[a]-from[a]);
        const float scale = 1/std::sqrt(std::max(v[0]*v[0]+v[1]*v[1]+v[2]*v[2],1e-12f));
        for (int a=0;a<3;++a) v[a] *= scale;
    };
    for (int i=0;i<outline.count;++i) {
        const int j = i+1 < outline.count ? i+1 : 0;
        if (height[i] >= 0) add(edge[i],edge[i],0);
        if ((height[i] >= 0) != (height[j] >= 0)) add(edge[i],edge[j],height[i]/(height[i]-height[j]));
    }
    float sum = 0;
    for (int i=0;i<count;++i) {
        const float *a = corner[i], *b = corner[i+1 < count ? i+1 : 0];
        const float x = a[0]*b[0]+a[1]*b[1]+a[2]*b[2], y = std::abs(x);
        float turn = (.8543985f+(.4965155f+.0145206f*y)*y)/(3.4175940f+(4.1616724f+y)*y);
        if (x <= 0) turn = .5f/std::sqrt(std::max(1-x*x,1e-7f))-turn;
        sum += turn*(n[0]*(a[1]*b[2]-a[2]*b[1])+n[1]*(a[2]*b[0]-a[0]*b[2])+n[2]*(a[0]*b[1]-a[1]*b[0]));
    }
    return std::min(1.f,std::abs(sum));
}

// The same share for a box that looks small, from its projected area. What
// dips below the horizon counts by the mean height of the rest.
float cover_far(const PhotoStage::Blocker& box, Vec3 point, Vec3 normal) {
    const Vec3 offset = box.center-point;
    float d[3], n[3], height = 0, half = 0, squared = 0;
    for (int a=0;a<3;++a) {
        d[a] = float(dot(offset,box.axis[a]));
        n[a] = float(dot(normal,box.axis[a]));
        height += d[a]*n[a];
        half += std::abs(n[a])*box.half[a];
        squared += d[a]*d[a];
    }
    if (height <= -half) return 0;
    if (height < half) height = (height+half)*(height+half)/(4*half);
    float x = std::abs(d[0]), z = std::abs(d[2]);
    if (box.round) { x = std::sqrt(x*x+z*z); z = 0; }
    const float area = 4*(x*box.half[1]*box.half[2]+std::abs(d[1])*box.half[0]*box.half[2]+z*box.half[0]*box.half[1]);
    return std::min(1.f,area*height/(3.14159265f*squared*squared));
}
}

double linear(double level) { return scene_light(255*level,false); }

Rgb linear(const std::array<int,3>& color) {
    return {scene_light(color[0],false),scene_light(color[1],false),scene_light(color[2],false)};
}

PhotoStage::PhotoStage(const std::shared_ptr<const Map>& map, const std::vector<RenderPart>& parts,
                       const std::vector<Bounds>& bounds) : map_(map) {
    const auto& light = map->light;
    // Authored shadows are partly filled, because nothing else would light
    // them. Here bounced light does part of that, so let them fall deeper.
    auto deepen = [](double strength) { return strength > 0 ? 1-.6*(1-strength) : 0; };
    // A map without authored light gets one sun in a softly lit room.
    ambient = light.ambient.value_or(.57);
    for (const auto& source : light.directionals) {
        const double intensity = light.ambient ? source.intensity : .5;
        if (intensity <= 0) continue;
        const double spread = std::max(.008,source.shadow_softness);
        auto reach = bounds;
        for (auto& b : reach) {
            const double margin = std::min(4.,1.05*spread*std::max(0.,b.high[1])/source.direction.y);
            for (int a : {0,2}) { b.low[a] -= margin; b.high[a] += margin; }
        }
        suns.push_back({source.direction,unit(source.direction),intensity,deepen(source.shadow_strength),spread,
                        ShadowGrid(reach,source.direction)});
        lean.x += intensity*suns.back().towards.x;
        lean.z += intensity*suns.back().towards.z;
    }
    if (const double size = std::hypot(lean.x,lean.z); size > 0)
        lean = {lean.x/size,lean.z/size};
    for (const auto& source : light.points) {
        if (source.intensity <= 0) continue;
        const double spread = std::max(.025,source.shadow_softness);
        auto reach = bounds;
        for (auto& b : reach) for (int a : {0,2}) { b.low[a] -= spread; b.high[a] += spread; }
        lamps.push_back({source,deepen(source.shadow_strength),spread,RayGrid(reach,source.position)});
    }
    floor = linear(map->materials.at(map->floor_material).base_color);

    // Index each blocker wherever it can hide a few percent.
    cell_ = std::max({map->columns,map->rows,1.})/40;
    left_ = -map->columns/2;
    top_ = -map->rows/2;
    columns_ = std::max(1,int(std::ceil(map->columns/cell_)));
    rows_ = std::max(1,int(std::ceil(map->rows/cell_)));
    std::vector<std::vector<uint32_t>> cells(size_t(columns_)*rows_);
    for (size_t i=0;i<parts.size();++i) {
        const auto& part = parts[i];
        const auto& shape = part.part;
        if (part.material.emission > 0) continue;
        ceiling = std::max(ceiling,bounds[i].high[1]);
        Vec3 half{shape.width/2,shape.height/2,shape.depth/2}, middle{0,shape.height/2,0};
        if (part.mesh) {
            const auto& b = part.mesh->bounds();
            half = {(b.high[0]-b.low[0])/2,(b.high[1]-b.low[1])/2,(b.high[2]-b.low[2])/2};
            middle = {(b.high[0]+b.low[0])/2,(b.high[1]+b.low[1])/2,(b.high[2]+b.low[2])/2};
        }
        // Use boxes of about equal area for the round shapes.
        if (shape.shape == Shape::cylinder) half = {.93*half.x,half.y,.93*half.z};
        if (shape.shape == Shape::ellipsoid) half = half*.81;
        const double area = 4*std::max({half.x*half.y,half.y*half.z,half.x*half.z});
        // Trim lies flush on something larger that hides the same sky.
        if (area < (part.fitted ? .02 : .004) || std::min({half.x,half.y,half.z}) < .004) continue;
        const auto& frame = part.transform;
        const auto tint = linear(part.color);
        Blocker blocker{frame.center+frame.world_vector(middle),
            {frame.world_vector({1,0,0}),frame.world_vector({0,1,0}),frame.world_vector({0,0,1})},
            {float(half.x),float(half.y),float(half.z)},float(area),
            {float(bounds[i].low[0]),float(bounds[i].low[1]),float(bounds[i].low[2])},
            {float(bounds[i].high[0]),float(bounds[i].high[1]),float(bounds[i].high[2])},
            {float(tint[0]),float(tint[1]),float(tint[2])},uint32_t(i+2),shape.shape == Shape::cylinder};
        const auto id = uint32_t(blockers_.size());
        blockers_.push_back(blocker);
        const double reach = std::min(double(farthest),std::sqrt(area/(least*pi)));
        auto column = [&](double x) { return std::clamp(int((x-left_)/cell_),0,columns_-1); };
        auto row = [&](double z) { return std::clamp(int((z-top_)/cell_),0,rows_-1); };
        for (int z=row(bounds[i].low[2]-reach);z<=row(bounds[i].high[2]+reach);++z)
            for (int x=column(bounds[i].low[0]-reach);x<=column(bounds[i].high[0]+reach);++x)
                cells[size_t(z)*columns_+x].push_back(id);
    }
    offsets_.push_back(0);
    for (const auto& list : cells) {
        entries_.insert(entries_.end(),list.begin(),list.end());
        offsets_.push_back(uint32_t(entries_.size()));
    }
}

PhotoStage::Surroundings PhotoStage::around(Vec3 point, Vec3 normal, uint32_t self) const {
    const int column = std::clamp(int((point.x-left_)/cell_),0,columns_-1);
    const int row = std::clamp(int((point.z-top_)/cell_),0,rows_-1);
    const size_t cell = size_t(row)*columns_+column;
    const float at[3]{float(point.x),float(point.y),float(point.z)}, facing[3]{float(normal.x),float(normal.y),float(normal.z)};
    Surroundings result;
    float& open = result.open;
    for (uint32_t i=offsets_[cell];i<offsets_[cell+1];++i) {
        const auto& box = blockers_[entries_[i]];
        if (box.part == self) continue;
        const float x = std::max({box.low[0]-at[0],0.f,at[0]-box.high[0]}), y = std::max({box.low[1]-at[1],0.f,at[1]-box.high[1]});
        const float z = std::max({box.low[2]-at[2],0.f,at[2]-box.high[2]}), beside = x*x+z*z;
        const float distance = beside+y*y, size = box.area/(3.14159265f*std::max(1e-5f,distance));
        if (size < least || distance >= farthest*farthest) continue;
        // Nothing below the horizon of the surface hides any sky.
        float highest = 0;
        for (int c=0;c<3;++c) highest += facing[c]*((facing[c] > 0 ? box.high[c] : box.low[c])-at[c]);
        if (highest <= 0) continue;
        float share = size < .2f ? cover_far(box,point,normal) : cover(box,point,normal);
        if (share < .003f) continue;
        // Fade out what is almost too small or too far away to count.
        if (size < 2.5f*least) share *= ease((size-least)/(1.5f*least));
        if (distance > (farthest-fading)*(farthest-fading)) share *= ease((farthest-std::sqrt(distance))/fading);
        float returned = .7f;
        if (at[1] < box.low[1]) returned -= .55f*(1-std::min(1.f,beside/(.06f*box.area+1e-6f)));
        for (int c=0;c<3;++c) result.bounce[c] += open*share*returned*box.tint[c];
        open *= 1-share;
        if (open < .03f) break;
    }
    return result;
}
}
