#include "render/software/photograph.hpp"
#include "core/lens.hpp"
#include "core/light.hpp"
#include "render/software/finish.hpp"
#include "render/software/refinement.hpp"

namespace sim::software {
namespace {
constexpr double shadow_reach = 30;
constexpr int probes = 12;
constexpr double room_gain = 2.1; // makes up for what walls and furniture hide

// Evenly spread over the unit square around the centre of an emitter.
std::array<std::array<double,2>,probes> emitter() {
    std::array<std::array<double,2>,probes> points{};
    for (int i=0;i<probes;++i) {
        double other = 0, half = .5;
        for (int bits=i;bits;bits/=2,half/=2) other += (bits&1)*half;
        points[i] = {(i+.5)/probes*2-1,(other+1./(2*probes))*2-1};
    }
    return points;
}

// A box with truly rounded corners, which soft goods need in silhouette.
bool round_hit(const RenderPart& part, double radius, const Ray& world, double near, double far, Surface* surface) {
    const auto& box = part.part;
    Ray ray{part.transform.local_vector(world.origin-part.transform.center),part.transform.local_vector(world.direction)};
    ray.origin.y -= box.height/2;
    const double half[3]{box.width/2,box.height/2,box.depth/2};
    const double origin[3]{ray.origin.x,ray.origin.y,ray.origin.z}, step[3]{ray.direction.x,ray.direction.y,ray.direction.z};
    double entry = -INFINITY, exit = INFINITY;
    for (int a=0;a<3;++a) {
        if (std::abs(step[a]) < 1e-12) {
            if (std::abs(origin[a]) > half[a]) return false;
            continue;
        }
        const double first = (-half[a]-origin[a])/step[a], second = (half[a]-origin[a])/step[a];
        entry = std::max(entry,std::min(first,second));
        exit = std::min(exit,std::max(first,second));
    }
    if (entry > exit || entry < near || entry > far) return false;
    const double speed = std::sqrt(dot(ray.direction,ray.direction));
    double t = entry;
    for (int i=0;i<32;++i) {
        // Distance to the rounded surface never overshoots it.
        const Vec3 p = ray.at(t);
        const Vec3 core{std::clamp(p.x,radius-half[0],half[0]-radius),std::clamp(p.y,radius-half[1],half[1]-radius),
                        std::clamp(p.z,radius-half[2],half[2]-radius)};
        const Vec3 out = p-core;
        const double distance = std::sqrt(dot(out,out))-radius;
        if (distance < 1e-5) {
            if (t > far) return false;
            if (surface) *surface = {t,part.transform.world_vector(unit(out)),{},{p.x/box.width+.5,p.z/box.depth+.5},{},1,false};
            return true;
        }
        t += distance/speed;
        if (t > exit) return false;
    }
    return false;
}

// Rigid edges are never perfectly sharp. Turn the normal within a few
// millimetres of them so that they catch light, as real ones do. A joined
// top runs into the ceiling. From afar the turn spreads over a whole pixel,
// or it would break up into dots.
Vec3 bevel(const VisualPart& part, Vec3 p, Vec3 n, bool joined, double size) {
    const double width = std::min(.006,.25*std::min({part.width,part.height,part.depth}));
    const double reach = std::max(width,size), depth = .85*width/reach;
    auto bend = [&](double inside, double side, double& axis) {
        if (inside < reach) axis += side*depth*(1-std::max(0.,inside)/reach);
    };
    if (part.shape == Shape::box || part.shape == Shape::strip) {
        const double y = p.y-part.height/2;
        if (std::abs(n.x) < .7) bend(part.width/2-std::abs(p.x),p.x < 0 ? -1 : 1,n.x);
        if (std::abs(n.y) < .7 && !(joined && y > 0)) bend(part.height/2-std::abs(y),y < 0 ? -1 : 1,n.y);
        if (std::abs(n.z) < .7) bend(part.depth/2-std::abs(p.z),p.z < 0 ? -1 : 1,n.z);
    } else if (part.shape == Shape::cylinder) {
        const double y = p.y-part.height/2, radius = std::min(part.width,part.depth)/2, r = std::hypot(p.x,p.z);
        if (std::abs(n.y) < .5) bend(part.height/2-std::abs(y),y < 0 ? -1 : 1,n.y);
        else if (radius-r < reach && r > 0) {
            const double turn = depth*(1-std::max(0.,radius-r)/reach);
            n.x += turn*p.x/r;
            n.z += turn*p.z/r;
        }
    } else return n;
    return unit(n);
}
}

class Photographer {
public:
    Photographer(const Map& scene, const std::vector<RenderPart>& parts, const std::vector<Bounds>& bounds,
                 const Bvh& bvh, const RayGrid* eye, const PhotoStage& stage, const CameraPose& camera, ImageSize size)
        : scene_(scene), parts_(parts), bounds_(bounds), bvh_(bvh), eye_(eye), stage_(stage), camera_(camera),
          size_(size), lens_(size,camera.projection.vertical_fov_degrees,camera.projection.barrel_distortion,
                             camera.projection.fisheye_fov_degrees),
          floor_(scene.materials.at(scene.floor_material)), sky_(linear(scene.materials.at("sky").base_color)),
          cosine_(std::cos(camera.projection.pitch_down)), sine_(std::sin(camera.projection.pitch_down)),
          ambient_(room_gain*linear(stage_.ambient)), dark_(linear(stage_.ambient)) {
        rounding_.reserve(parts.size());
        for (const auto& part : parts) {
            const double radius = soft_radius(part.part,part.material);
            rounding_.push_back(radius >= .004 && !part.mesh ? radius : 0);
        }
    }

    std::optional<LinearRgbImage> expose(TilePool& tiles, const std::atomic_bool& obsolete) {
        const int width = size_.width, height = size_.height;
        const size_t count = size_t(width)*height;
        pixels_.resize(count);
        near_.size(width,height,2);
        far_.size(width,height,4);
        wide_.size(width,height,8);
        mirror_.assign(far_.samples.size(),{});
        polish_ = mirror_;
        lights_ = stage_.suns.size()+stage_.lamps.size();
        lit_.assign(near_.samples.size()*lights_,255);
        hard_.assign(near_.samples.size(),0);
        direct_.assign(near_.samples.size(),{});
        LinearRgbImage image{size_,std::vector<double>(3*count)};
        auto each = [&](int w, int h, const auto& visit) {
            constexpr int across = 64, down = 16;
            const int columns = (w-1)/across+1, rows = (h-1)/down+1;
            tiles.run(size_t(columns)*rows,[&](size_t index) {
                if (obsolete.load(std::memory_order_relaxed)) return;
                const int x0 = int(index%columns)*across, y0 = int(index/columns)*down;
                for (int y=y0;y<std::min(h,y0+down);++y) for (int x=x0;x<std::min(w,x0+across);++x) visit(x,y);
            });
            return !obsolete.load(std::memory_order_relaxed);
        };
        // See first. Gather surrounding light on a coarse grid, and again on
        // finer ones only where it changes. Then shade. Each pass reads only
        // what the one before completed.
        if (!each(width,height,[&](int x, int y) { look(x,y); })) return std::nullopt;
        if (!each(wide_.width,wide_.height,[&](int i, int j) { gather(wide_,i,j); })) return std::nullopt;
        if (!each(far_.width,far_.height,[&](int i, int j) { follow(wide_,far_,i,j); reflect(i,j); })) return std::nullopt;
        if (!each(far_.width,far_.height,[&](int i, int j) { polish(i,j); })) return std::nullopt;
        if (!each(near_.width,near_.height,[&](int i, int j) { follow(far_,near_,i,j); illuminate(i,j); })) return std::nullopt;
        if (!each(width,height,[&](int x, int y) {
            const auto color = shade(x,y);
            std::copy(color.begin(),color.end(),image.channels.data()+3*index(x,y));
        })) return std::nullopt;
        if (!refine(image,each)) return std::nullopt;
        return image;
    }

private:
    struct Pixel {
        uint32_t part = 0; // 0 for nothing, 1 for the floor, else an offset index
        uint16_t blocked = 0; // one probe per light
        float distance = 0;
        float view[3]{}, normal[3]{};
        float light[3]{}, shine[3]{};
        Vec3 sight() const { return {view[0],view[1],view[2]}; }
    };
    // Light from all around one point, with the surface it belongs to.
    struct Ambient {
        uint32_t part = 0;
        float normal[3]{}, light[3]{}, open = 1;
    };
    struct Grid {
        int pitch = 1, width = 0, height = 0;
        std::vector<Ambient> samples;
        void size(int w, int h, int step) {
            pitch = step;
            width = (w-1)/step+1;
            height = (h-1)/step+1;
            samples.assign(size_t(width)*height,{});
        }
        const Ambient& at(int i, int j) const { return samples[size_t(j)*width+i]; }
    };
    // Light straight from the sources, and how brightly they glint.
    struct Direct { float light[3]{}, glint[3]{}; };
    struct Sight { uint32_t part = 0; Surface surface{}; };

    const Map& scene_;
    const std::vector<RenderPart>& parts_;
    const std::vector<Bounds>& bounds_;
    const Bvh& bvh_;
    const RayGrid* eye_;
    const PhotoStage& stage_;
    const CameraPose& camera_;
    const ImageSize size_;
    const LensRays lens_;
    const Material& floor_;
    const Rgb sky_;
    const double cosine_, sine_, ambient_, dark_;
    std::vector<double> rounding_;
    std::vector<Pixel> pixels_;
    Grid near_, far_, wide_;
    std::vector<std::array<float,3>> mirror_, polish_; // on the far grid, raw and averaged
    size_t lights_ = 0;
    std::vector<unsigned char> lit_; // share of each light at every near sample
    std::vector<uint16_t> hard_; // lights whose shadow has a sharp edge near it
    std::vector<Direct> direct_;

    size_t index(int x, int y) const { return size_t(y)*size_.width+x; }
    const Material& material(uint32_t part) const { return part == 1 ? floor_ : parts_[part-2].material; }
    const std::array<int,3>& base(uint32_t part) const { return part == 1 ? floor_.base_color : parts_[part-2].color; }

    Vec3 ray(double x, double y) const {
        const auto v = lens_.at(x,y);
        const double ahead = v.z*cosine_+v.y*sine_;
        const Vec d = camera_.direction;
        return {d.x*ahead-d.z*v.x,-v.z*sine_+v.y*cosine_,d.z*ahead+d.x*v.x};
    }

    bool meet(size_t i, const Ray& ray, double near, double far, Surface* surface) const {
        return rounding_[i] > 0 ? round_hit(parts_[i],rounding_[i],ray,near,far,surface)
                                : parts_[i].intersect(ray,near,far,surface);
    }

    Sight see(const Ray& ray, double near, double far, bool primary) const {
        Sight sight;
        double closest = far;
        if (ray.direction.y < -1e-12) {
            const double distance = -ray.origin.y/ray.direction.y;
            const auto point = ray.at(distance);
            if (distance >= near && distance < far && std::abs(point.x) <= scene_.columns/2 && std::abs(point.z) <= scene_.rows/2) {
                closest = distance;
                sight.part = 1;
                sight.surface = {distance,{0,1,0},{},{point.x/scene_.columns+.5,point.z/scene_.rows+.5},{},1,true};
            }
        }
        const BoundsRay box(ray.origin,ray.direction);
        auto visit = [&](size_t i) {
            if (!bounds_[i].intersects(box,near,closest)) return false;
            Surface candidate;
            if (meet(i,ray,near,closest,&candidate) && (candidate.distance < closest || i+2 < sight.part)) {
                closest = candidate.distance;
                sight = {uint32_t(i+2),candidate};
            }
            return false;
        };
        if (primary && eye_ && eye_->indexed()) {
            double depth;
            for (const auto& entry : eye_->candidates(ray.direction,depth)) {
                if (entry.depth > closest*depth) break;
                visit(entry.index);
            }
        } else bvh_.intersect(box,near,closest,visit);
        return sight;
    }

    Sight see(double x, double y, Ray& sightline) const {
        sightline = {camera_.position,ray(x,y)};
        if (dot(sightline.direction,sightline.direction) == 0) return {}; // beyond the image circle
        return see(sightline,camera_.projection.near,camera_.projection.far,true);
    }

    bool hidden(const PhotoStage::Sun& sun, Vec3 start, double u, double v) const {
        const Vec3 towards{sun.direction.x+u*sun.spread,sun.direction.y,sun.direction.z+v*sun.spread};
        const Ray ray{start,towards};
        const BoundsRay box(start,towards);
        auto blocks = [&](size_t i) {
            return !parts_[i].material.emission && bounds_[i].intersects(box,0,shadow_reach) && meet(i,ray,0,shadow_reach,nullptr);
        };
        if (!sun.grid.indexed()) {
            double far = shadow_reach;
            return bvh_.intersect(box,0,far,blocks);
        }
        const auto* candidates = sun.grid.candidates(start);
        return candidates && std::any_of(candidates->begin(),candidates->end(),blocks);
    }

    bool hidden(const PhotoStage::Lamp& lamp, Vec3 start, double u, double v) const {
        const Ray ray{start,lamp.light.position+Vec3{u*lamp.spread,0,v*lamp.spread}-start};
        const BoundsRay box(start,ray.direction);
        double far = 1;
        auto blocks = [&](size_t i) {
            return !parts_[i].material.emission && bounds_[i].intersects(box,0,far) && meet(i,ray,0,far,nullptr);
        };
        if (!lamp.grid.indexed()) return bvh_.intersect(box,0,far,blocks);
        double depth;
        for (const auto& entry : lamp.grid.candidates(start-lamp.light.position,depth)) {
            if (entry.depth > depth) break;
            if (blocks(entry.index)) return true;
        }
        return false;
    }

    // Calls visit(light index, light, direction, level) for lights that face
    // the surface. Calling level yields the colour and strength of its light
    // here. Levels add up in linear light.
    template<class Visit>
    void each_light(Vec3 point, Vec3 normal, Visit&& visit) const {
        int id = 0;
        for (const auto& sun : stage_.suns) {
            const double facing = dot(normal,sun.towards);
            if (facing > 0) visit(id,sun,sun.towards,[&]() -> Rgb {
                const double level = linear(stage_.ambient+sun.level*facing)-dark_;
                return {level,level,level};
            });
            ++id;
        }
        for (const auto& lamp : stage_.lamps) {
            const auto& light = lamp.light;
            const Vec3 delta = light.position-point;
            const double d2 = dot(delta,delta), q = d2/(light.range*light.range), facing = dot(normal,delta);
            if (q < 1 && facing > 0) {
                const double distance = std::sqrt(d2), fade = 1-q*q;
                visit(id,lamp,delta*(1/distance),[&]() -> Rgb {
                    const double power = light.intensity*fade*fade/(1+d2)*facing/distance;
                    Rgb level;
                    for (int c=0;c<3;++c) level[c] = linear(stage_.ambient+power*light.color[c]/255.)-dark_;
                    return level;
                });
            }
            ++id;
        }
    }

    static Vec3 lift(Vec3 point, Vec3 normal) { return point+normal*.0012; }

    static bool probed(int x, int y) { return !((x+y)&1); }

    void look(int x, int y) {
        Ray sightline;
        const auto sight = see(x+.5,y+.5,sightline);
        auto& pixel = pixels_[index(x,y)];
        pixel.part = sight.part;
        pixel.view[0] = float(sightline.direction.x);
        pixel.view[1] = float(sightline.direction.y);
        pixel.view[2] = float(sightline.direction.z);
        if (!sight.part) return;
        const auto& n = sight.surface.normal;
        pixel.distance = float(sight.surface.distance);
        pixel.normal[0] = float(n.x);
        pixel.normal[1] = float(n.y);
        pixel.normal[2] = float(n.z);
        if (!probed(x,y) || material(sight.part).emission > 0) return;
        // One ray to one corner of each light. Neighbours try the others.
        const double u = x&1 ? .8 : -.8, v = (x+y)&2 ? .8 : -.8;
        const Vec3 point = sightline.at(sight.surface.distance), start = lift(point,n);
        each_light(point,n,[&](int id, const auto& light, Vec3, const auto&) {
            if (light.strength > 0 && hidden(light,start,u,v)) pixel.blocked |= uint16_t(1u<<id);
        });
    }

    // Light from all around, less what nearby parts hide, plus what they
    // return in their own colour. Undersides are dark, upright faces are lit.
    Ambient around(Vec3 point, Vec3 normal, uint32_t self) const {
        const auto seen = stage_.around(point,normal,self);
        Ambient result;
        result.open = seen.open;
        const double up = (1+normal.y)/2, side = 1+.10*(normal.x*stage_.lean.x+normal.z*stage_.lean.z);
        for (int c=0;c<3;++c)
            result.light[c] = float(ambient_*side*(.3+.7*(up+(1-up)*.8*stage_.floor[c]))*(seen.open+seen.bounce[c]));
        return result;
    }

    static double fresnel(double facing) {
        const double t = 1-std::clamp(facing,0.,1.), t2 = t*t;
        return .04+.96*t2*t2*t;
    }

    // Colour of whatever a polished surface reflects, lit roughly.
    Rgb reflected(Vec3 point, Vec3 direction) const {
        const auto sight = see({point,direction},1e-4,camera_.projection.far,false);
        if (!sight.part) return sky_;
        const auto& surface = material(sight.part);
        const auto& color = base(sight.part);
        if (surface.emission > 0)
            return {scene_light(color[0]*surface.emission,true),scene_light(color[1]*surface.emission,true),
                    scene_light(color[2]*surface.emission,true)};
        auto result = linear(color);
        double level = ambient_*(.55+.25*sight.surface.normal.y);
        for (const auto& sun : stage_.suns)
            level += .4*std::max(0.,linear(stage_.ambient+sun.level*dot(sight.surface.normal,sun.towards))-dark_);
        for (double& channel : result) channel *= level;
        return result;
    }

    // Exact surrounding light at one sample of a grid.
    void gather(Grid& grid, int i, int j) const {
        const int x = i*grid.pitch, y = j*grid.pitch;
        const auto& pixel = pixels_[index(x,y)];
        auto& result = grid.samples[size_t(j)*grid.width+i];
        const Vec3 view = pixel.sight();
        if (!pixel.part) {
            if (ceiling(view)) result = around(overhead(view),{0,-1,0},0);
            return;
        }
        if (material(pixel.part).emission <= 0)
            result = around(camera_.position+view*pixel.distance,{pixel.normal[0],pixel.normal[1],pixel.normal[2]},pixel.part);
        result.part = pixel.part;
        std::copy(std::begin(pixel.normal),std::end(pixel.normal),result.normal);
    }

    // A finer grid interpolates the coarser one across an even surface.
    void follow(const Grid& coarse, Grid& fine, int i, int j) const {
        const int x = i*fine.pitch, y = j*fine.pitch;
        auto& result = fine.samples[size_t(j)*fine.width+i];
        if (x%coarse.pitch == 0 && y%coarse.pitch == 0) {
            result = coarse.at(x/coarse.pitch,y/coarse.pitch);
            return;
        }
        float change = 0;
        Ambient even;
        if (blend(coarse,x,y,pixels_[index(x,y)],even,&change) > .99f && change < .07f) result = even;
        else gather(fine,i,j);
    }

    static float turn(const float* a, const float* b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }

    // The samples around a pixel that lie on its surface.
    struct Nearby {
        size_t at[4];
        float weight[4];
        int count = 0;
    };

    // Weighted light of those samples. Returns their total weight, and how
    // much they differ if asked.
    float blend(const Grid& grid, int x, int y, const Pixel& pixel, Ambient& result, float* change = nullptr, Nearby* nearby = nullptr) const {
        const int i0 = x/grid.pitch, j0 = y/grid.pitch;
        const float u = float(x%grid.pitch)/grid.pitch, v = float(y%grid.pitch)/grid.pitch;
        float total = 0, low = 1e9f, high = 0;
        result = {};
        result.open = 0;
        const int i1 = std::min(i0+(u > 0),grid.width-1), j1 = std::min(j0+(v > 0),grid.height-1);
        for (int j=j0;j<=j1;++j) for (int i=i0;i<=i1;++i) {
            const auto& other = grid.at(i,j);
            if (other.part != pixel.part) continue;
            const float weight = (i == i0 ? 1-u : u)*(j == j0 ? 1-v : v);
            if (pixel.part && turn(pixel.normal,other.normal) < .9f) continue;
            for (int c=0;c<3;++c) result.light[c] += weight*other.light[c];
            result.open += weight*other.open;
            total += weight;
            if (nearby) {
                nearby->at[nearby->count] = size_t(j)*grid.width+i;
                nearby->weight[nearby->count++] = weight;
            }
            low = std::min(low,other.light[1]);
            high = std::max(high,other.light[1]);
        }
        if (total > 0) {
            for (float& channel : result.light) channel /= total;
            result.open /= total;
        }
        result.part = pixel.part;
        std::copy(std::begin(pixel.normal),std::end(pixel.normal),result.normal);
        if (change) *change = high > 0 ? (high-low)/high : 0;
        return total;
    }

    // Trace what a polished surface mirrors, with a little of its roughness.
    // A wide average over the same surface supplies the rest.
    void reflect(int i, int j) {
        const int x = i*far_.pitch, y = j*far_.pitch;
        const auto& pixel = pixels_[index(x,y)];
        if (!pixel.part || material(pixel.part).emission > 0) return;
        const Vec3 normal{pixel.normal[0],pixel.normal[1],pixel.normal[2]}, view = pixel.sight(), towards = unit(view);
        const double gloss = gloss_of(material(pixel.part));
        if (gloss < .1 || gloss*fresnel(-dot(normal,towards)) < .01) return;
        const double u = ((i&1)*2+(j&1)-1.5)*.02, v = ((j&1)*2+((i>>1)&1)-1.5)*.02;
        const Vec3 tangent = unit(std::abs(normal.y) < .9 ? cross(normal,{0,1,0}) : cross(normal,{1,0,0}));
        const Vec3 slope = unit(normal+tangent*u+cross(normal,tangent)*v);
        Vec3 direction = towards-slope*(2*dot(slope,towards));
        if (dot(direction,normal) < .01) direction = direction+normal*(.01-dot(direction,normal));
        const auto color = reflected(lift(camera_.position+view*pixel.distance,normal),direction);
        for (int c=0;c<3;++c) mirror_[size_t(j)*far_.width+i][c] = float(std::min(3.,color[c]));
    }

    // Tent average over five by five coarse samples of one surface.
    void polish(int i0, int j0) {
        const auto& self = far_.at(i0,j0);
        if (!self.part || gloss_of(material(self.part)) < .1) return;
        auto& result = polish_[size_t(j0)*far_.width+i0];
        float total = 0;
        for (int j=std::max(0,j0-2);j<=std::min(far_.height-1,j0+2);++j) for (int i=std::max(0,i0-2);i<=std::min(far_.width-1,i0+2);++i) {
            const auto& other = far_.at(i,j);
            if (other.part != self.part || turn(self.normal,other.normal) < .97f) continue;
            const float weight = float((3-std::abs(i-i0))*(3-std::abs(j-j0)));
            const auto& color = mirror_[size_t(j)*far_.width+i];
            for (int c=0;c<3;++c) result[c] += weight*color[c];
            total += weight;
        }
        for (float& channel : result) channel /= total;
    }

    bool mirrored(int x, int y, const Pixel& pixel, float* result) const {
        const int i0 = x/far_.pitch, j0 = y/far_.pitch;
        const float u = float(x%far_.pitch)/far_.pitch, v = float(y%far_.pitch)/far_.pitch;
        float total = 0;
        for (int j=j0;j<=std::min(j0+1,far_.height-1);++j) for (int i=i0;i<=std::min(i0+1,far_.width-1);++i) {
            const auto& other = far_.at(i,j);
            if (other.part != pixel.part || turn(pixel.normal,other.normal) < .9f) continue;
            const float weight = (i == i0 ? 1-u : u)*(j == j0 ? 1-v : v);
            const auto& color = polish_[size_t(j)*far_.width+i];
            for (int c=0;c<3;++c) result[c] += weight*color[c];
            total += weight;
        }
        if (total < .1f) return false;
        for (int c=0;c<3;++c) result[c] /= total;
        return true;
    }

    // Highlight of a light on a polished surface, for a gloss of one.
    static double glint(Vec3 normal, Vec3 direction, Vec3 towards, double gloss) {
        if (gloss <= .04) return 0;
        const double half = std::max(0.,dot(normal,unit(direction-towards))), tight = 20+140*gloss;
        return tight*(1-half) > 7 ? 0 : .8*std::pow(half,tight); // less than a thousandth is left
    }

    // Light from the sources at a near sample. Where the probes around it
    // agree, each one is fully on or off. Only a penumbra needs the whole
    // emitter.
    void illuminate(int i, int j) {
        const int x = i*near_.pitch, y = j*near_.pitch;
        const auto& pixel = pixels_[index(x,y)];
        if (!pixel.part || !lights_ || material(pixel.part).emission > 0) return;
        int near = 0, hits[16]{};
        for (int b=std::max(0,y-2);b<=std::min(size_.height-1,y+2);++b) for (int a=std::max(0,x-2);a<=std::min(size_.width-1,x+2);++a) {
            const auto& other = pixels_[index(a,b)];
            if (!probed(a,b) || other.part != pixel.part) continue;
            ++near;
            for (int id=0,bits=other.blocked;bits;++id,bits>>=1) hits[id] += bits&1;
        }
        const size_t at = size_t(j)*near_.width+i;
        const double gloss = gloss_of(material(pixel.part));
        const Vec3 normal{pixel.normal[0],pixel.normal[1],pixel.normal[2]}, view = pixel.sight(), towards = unit(view);
        const Vec3 point = camera_.position+view*pixel.distance;
        auto& direct = direct_[at];
        each_light(point,normal,[&](int id, const auto& light, Vec3 direction, const auto& strength) {
            double share = 1;
            if (light.strength > 0 && hits[id]) {
                if (near >= 4 && hits[id] == near) share = 1-light.strength;
                else {
                    share = full_light(light,point,normal);
                    if (share > 1-.1*light.strength || share < 1-.9*light.strength) hard_[at] |= uint16_t(1u<<id);
                }
                lit_[at*lights_+id] = static_cast<unsigned char>(255*share+.5);
            }
            const double spark = glint(normal,direction,towards,gloss);
            const Rgb level = strength();
            for (int c=0;c<3;++c) {
                direct.light[c] += float(share*level[c]);
                direct.glint[c] += float(share*level[c]*spark);
            }
        });
    }

    Vec3 overhead(Vec3 view) const { return camera_.position+view*((stage_.ceiling-camera_.position.y)/view.y); }

    bool ceiling(Vec3 view) const {
        if (stage_.ceiling < 1.2 || view.y <= 1e-3) return false;
        const Vec3 point = overhead(view);
        return std::abs(point.x) <= scene_.columns/2 && std::abs(point.z) <= scene_.rows/2;
    }

    Look examine(const Sight& sight, Vec3 towards, Vec3 point, double x, double y, Vec3& normal) const {
        const auto& n = sight.surface.normal;
        // The pixel stretches along a grazing surface. Use the side of the
        // square with the same area. Pile stands up, so it stretches less.
        const bool pile = material(sight.part).texture.kind == TextureKind::carpet;
        const double facing = std::max(.02,std::abs(dot(n,towards))), slant = std::sqrt(facing);
        const double width = sight.surface.distance*lens_.pixel(x,y), footprint = width/(pile ? std::sqrt(slant) : slant);
        // How far the stretched pixel reaches along each axis of a frame.
        auto spread = [&](Vec3 up, Vec3 view) -> Vec3 {
            if (!has_joints(material(sight.part))) return {};
            const Vec3 ahead = unit(view-up*dot(up,view)), side = cross(up,ahead);
            auto reach = [&](double a, double b) { return width*std::sqrt(a*a/(facing*facing)+b*b); };
            return {reach(ahead.x,side.x),reach(ahead.y,side.y),reach(ahead.z,side.z)};
        };
        if (sight.part == 1) {
            auto look = finish(floor_,floor_.base_color,nullptr,point,{0,1,0},sight.surface.uv,footprint,spread({0,1,0},towards));
            normal = unit(n+look.tilt);
            return look;
        }
        const auto& part = parts_[sight.part-2];
        const Vec3 local = part.transform.local_vector(point-part.transform.center), level = part.transform.local_vector(n);
        auto look = finish(part.material,part.color,&part.part,local,level,sight.surface.uv,footprint,
                           spread(level,part.transform.local_vector(towards)));
        const bool joined = part.transform.center.y+part.part.height > stage_.ceiling-.01;
        const Vec3 shaped = rounding_[sight.part-2] > 0 || part.mesh ? level : bevel(part.part,local,level,joined,footprint);
        normal = part.transform.world_vector(unit(shaped+look.tilt));
        return look;
    }

    // Direct, surrounding and mirrored light for one pixel. Visible returns
    // how much of a light reaches the point. An even surface without relief
    // can take its direct light from the samples around it instead.
    template<class Visible>
    Look expose(const Sight& sight, const Ray& sightline, double x, double y, const Ambient& around, const Direct* even,
                Pixel& out, Visible&& visible) const {
        const Vec3 point = sightline.at(sight.surface.distance), towards = unit(sightline.direction);
        Vec3 normal;
        const auto look = examine(sight,towards,point,x,y,normal);
        const Vec3 turned = normal-sight.surface.normal;
        Rgb light, shine{};
        if (even && dot(turned,turned) < 1e-8) for (int c=0;c<3;++c) {
            light[c] = around.light[c]+even->light[c];
            shine[c] = look.gloss*even->glint[c];
        } else {
            // Relief tilts a surface towards or away from the light above it.
            const double relief = std::max(.3,1+.5*turned.y+.35*(turned.x*stage_.lean.x+turned.z*stage_.lean.z));
            for (int c=0;c<3;++c) light[c] = around.light[c]*relief;
            each_light(point,normal,[&](int id, const auto& source, Vec3 direction, const auto& strength) {
                const double share = visible(id,source,point,sight.surface.normal);
                if (share <= 0) return;
                const Rgb level = strength();
                const double spark = look.gloss*glint(normal,direction,towards,look.gloss);
                for (int c=0;c<3;++c) {
                    light[c] += share*level[c];
                    shine[c] += share*level[c]*spark;
                }
            });
        }
        const double facing = std::clamp(-dot(normal,towards),0.,1.), rim = (1-facing)*(1-facing);
        const double mirror = look.gloss*fresnel(facing), fuzz = sheen_of(material(sight.part))*rim*(1-facing);
        const Vec3 bounce = towards-normal*(2*dot(normal,towards));
        float mirrors[3]{};
        const bool traced = look.gloss >= .05 && mirror > .004 && out.part && mirrored(int(x),int(y),out,mirrors);
        const double room = ambient_*(.45+.25*bounce.y)*around.open;
        for (int c=0;c<3;++c) {
            out.shine[c] = float(shine[c]+mirror*(traced ? mirrors[c] : room)+fuzz*light[c]);
            out.light[c] = float(light[c]*(1-mirror));
        }
        return look;
    }

    static Rgb combine(const Look& look, const Pixel& pixel) {
        Rgb color;
        for (int c=0;c<3;++c) color[c] = look.albedo[c]*pixel.light[c]+pixel.shine[c];
        return color;
    }

    Rgb glow(uint32_t part) const {
        const auto& color = base(part);
        const double gain = material(part).emission;
        return {scene_light(color[0]*gain,true),scene_light(color[1]*gain,true),scene_light(color[2]*gain,true)};
    }

    Rgb ceiling(Vec3 view, const Ambient& around) const {
        if (dot(view,view) == 0) return {};
        if (!ceiling(view)) return sky_;
        Rgb color;
        for (int c=0;c<3;++c) color[c] = sky_[c]*std::min(1.,.25+.75*around.light[c]/std::max(1e-9,ambient_*(.3+.56*stage_.floor[c])));
        return color;
    }

    template<class Light>
    double full_light(const Light& light, Vec3 point, Vec3 normal) const {
        static const auto pattern = emitter();
        const Vec3 start = lift(point,normal);
        int blocked = 0;
        if (light.spread < .03) { // almost a point, which its corners mostly settle
            for (double v : {-.9,.9}) blocked += hidden(light,start,v,-v)+hidden(light,start,v,v);
            if (blocked%4 == 0) return 1-light.strength*blocked/4;
            blocked = 0;
        }
        for (const auto& at : pattern) blocked += hidden(light,start,at[0],at[1]);
        return 1-light.strength*blocked/probes;
    }

    // Whether the edge of a hard shadow passes close to a pixel.
    bool edged(const Nearby& nearby) const {
        for (int i=0;i<nearby.count;++i) if (hard_[nearby.at[i]]) return true;
        return false;
    }

    // How much of one light reaches a pixel. A soft shadow blends the samples
    // around it. Along a hard edge the nearest probes tell which side it is
    // on, and a pixel right on the edge sends its own rays.
    template<class Light>
    double reach(const Light& light, int id, int x, int y, const Pixel& pixel, const Nearby& nearby, float total, Vec3 point, Vec3 normal) const {
        if (light.strength <= 0) return 1;
        int low = 255, high = 0;
        bool hard = !nearby.count;
        const int i0 = x/near_.pitch, j0 = y/near_.pitch;
        for (int j=j0;j<=std::min(j0+1,near_.height-1);++j) for (int i=i0;i<=std::min(i0+1,near_.width-1);++i) {
            const size_t at = size_t(j)*near_.width+i;
            if (near_.samples[at].part != pixel.part) continue;
            hard |= hard_[at]>>id&1;
            low = std::min(low,int(lit_[at*lights_+id]));
            high = std::max(high,int(lit_[at*lights_+id]));
        }
        const bool apart = high-low > 115*light.strength;
        if (hard || apart) {
            int seen = 0, blocked = 0;
            for (int b=std::max(0,y-1);b<=std::min(size_.height-1,y+1);++b) for (int a=std::max(0,x-1);a<=std::min(size_.width-1,x+1);++a) {
                const auto& other = pixels_[index(a,b)];
                if (!probed(a,b) || other.part != pixel.part) continue;
                ++seen;
                blocked += other.blocked>>id&1;
            }
            if (!nearby.count || !seen || (blocked && blocked < seen)) return sharp(light,x,y,point,normal);
            if (apart) return blocked ? 1-light.strength : 1;
        }
        double sum = 0;
        for (int i=0;i<nearby.count;++i) sum += nearby.weight[i]*lit_[nearby.at[i]*lights_+id];
        return sum/(255.*total);
    }

    // Four rays from points spread over the pixel, each to its own part of
    // the emitter.
    template<class Light>
    double sharp(const Light& light, int x, int y, Vec3 point, Vec3 normal) const {
        constexpr double offsets[4][2]{{.875,.625},{.375,.875},{.125,.375},{.625,.125}};
        const double plane = dot(normal,point-camera_.position);
        int blocked = 0;
        for (const auto& at : offsets) {
            const Vec3 view = ray(x+at[0],y+at[1]);
            const double slope = dot(normal,view), t = slope != 0 ? plane/slope : 0;
            Vec3 start = camera_.position+view*t;
            const Vec3 away = start-point;
            if (!(t > 0) || dot(away,away) > .0025) start = point;
            blocked += hidden(light,lift(start,normal),2*at[0]-1,2*at[1]-1);
        }
        return 1-light.strength*blocked/4;
    }

    Rgb shade(int x, int y) {
        auto& pixel = pixels_[index(x,y)];
        const Ray sightline{camera_.position,pixel.sight()};
        const Vec3 point = sightline.at(pixel.distance);
        Ambient around;
        Nearby nearby;
        const float total = blend(near_,x,y,pixel,around,nullptr,&nearby);
        if (!pixel.part) return ceiling(sightline.direction,around);
        if (material(pixel.part).emission > 0) return glow(pixel.part);
        const Vec3 normal{pixel.normal[0],pixel.normal[1],pixel.normal[2]};
        // Fine parts that no sample reached gather light on the spot.
        if (total < .2f) around = this->around(point,normal,pixel.part);
        Sight sight{pixel.part,{pixel.distance,normal,{},{},{},1,false}};
        if (pixel.part == 1) sight.surface.uv = {point.x/scene_.columns+.5,point.z/scene_.rows+.5};
        else {
            const auto& part = parts_[pixel.part-2];
            if (part.mesh || part.material.texture.kind == TextureKind::image || part.material.texture.kind == TextureKind::kilim ||
                part.material.texture.kind == TextureKind::patterned_rug)
                meet(pixel.part-2,sightline,pixel.distance*.999,pixel.distance*1.001,&sight.surface);
        }
        Direct even;
        const bool calm = nearby.count && !edged(nearby);
        if (calm) for (int i=0;i<nearby.count;++i) {
            const auto& other = direct_[nearby.at[i]];
            const float weight = nearby.weight[i]/total;
            for (int c=0;c<3;++c) {
                even.light[c] += weight*other.light[c];
                even.glint[c] += weight*other.glint[c];
            }
        }
        return combine(expose(sight,sightline,x+.5,y+.5,around,calm ? &even : nullptr,pixel,
                              [&](int id, const auto& light, Vec3 at, Vec3 up) {
            return reach(light,id,x,y,pixel,nearby,total,at,up);
        }),pixel);
    }

    // Add up to four rays where neighbouring pixels disagree. Rank the edges by
    // contrast and refine at most a quarter of the frame, which bounds the
    // work in any scene and does not depend on the order of the tiles.
    template<class Each>
    bool refine(LinearRgbImage& image, const Each& each) {
        const int width = size_.width, height = size_.height;
        const auto mask = refinement(image,[&](size_t i) { return pixels_[i].part; });
        const auto& edge = mask.first;
        const int threshold = mask.second;
        return each(width,height,[&](int x, int y) {
            const size_t i = index(x,y);
            if (edge[i] < threshold) return;
            double* channels = image.channels.data()+3*i;
            constexpr double offsets[4][2]{{.875,.625},{.125,.375},{.375,.875},{.625,.125}};
            const int rays = edge[i] < 48 ? 2 : edge[i] < 110 ? 3 : 4; // steps of a faint edge stay below the noise
            Rgb sum{channels[0],channels[1],channels[2]};
            for (int r=0;r<rays;++r) {
                const auto color = again(x,y,x+offsets[r][0],y+offsets[r][1]);
                for (int c=0;c<3;++c) sum[c] += color[c];
            }
            for (int c=0;c<3;++c) channels[c] = sum[c]/(rays+1);
        });
    }

    // One extra ray. Borrow the light of a neighbour on the same surface,
    // since only the outline and the pattern change within a pixel.
    Rgb again(int x, int y, double at_x, double at_y) const {
        Ray sightline;
        const auto sight = see(at_x,at_y,sightline);
        if (!sight.part) return ceiling(sightline.direction,ceiling(sightline.direction) ? around(overhead(sightline.direction),{0,-1,0},0) : Ambient{});
        if (material(sight.part).emission > 0) return glow(sight.part);
        const auto& n = sight.surface.normal;
        const Pixel* donor = nullptr;
        float best = .8f;
        for (int j=std::max(0,y-1);j<=std::min(size_.height-1,y+1);++j)
            for (int i=std::max(0,x-1);i<=std::min(size_.width-1,x+1);++i) {
                const auto& other = pixels_[index(i,j)];
                if (other.part != sight.part) continue;
                const float turn = float(n.x*other.normal[0]+n.y*other.normal[1]+n.z*other.normal[2])+(i == x && j == y ? .01f : 0);
                if (turn > best) { best = turn; donor = &other; }
            }
        const Vec3 point = sightline.at(sight.surface.distance);
        if (donor) {
            Vec3 normal;
            return combine(examine(sight,unit(sightline.direction),point,at_x,at_y,normal),*donor);
        }
        Pixel own;
        const auto look = expose(sight,sightline,at_x,at_y,around(point,n,sight.part),nullptr,own,[&](int, const auto& light, Vec3 p, Vec3 normal) {
            return light.strength > 0 && hidden(light,lift(p,normal),0,0) ? 1-light.strength : 1.;
        });
        return combine(look,own);
    }
};

std::optional<LinearRgbImage> photograph(const Map& scene, const std::vector<RenderPart>& parts,
    const std::vector<Bounds>& bounds, const Bvh& bvh, const RayGrid* eye, const PhotoStage& stage,
    const CameraPose& camera, ImageSize size, TilePool& tiles, const std::atomic_bool& obsolete) {
    return Photographer(scene,parts,bounds,bvh,eye,stage,camera,size).expose(tiles,obsolete);
}
}
