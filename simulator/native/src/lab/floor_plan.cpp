#include "lab/floor_plan.hpp"
#include "lab/clearance.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
constexpr Tone outside{10,10,10}, ground{36,36,36}, pad{58,54,44}, overhead{56,56,56}, solid{122,122,122};
using Path = std::vector<Vec>;

// Coverage collects before it is blended once, so that the joints of a path
// and the corners of an outline never show.
class Drawing {
public:
    Drawing(PlanView view, ImageSize size) : scale_(size.width/view.width), center_(view.center),
        image_{size,std::vector<unsigned char>(std::size_t(size.width)*size.height*3,outside.r)},
        coverage_(std::size_t(size.width)*size.height) {}

    double scale() const { return scale_; }
    Vec place(Vec p) const {
        return {image_.size.width/2.+(p.x-center_.x)*scale_,image_.size.height/2.+(p.z-center_.z)*scale_};
    }

    void box(const Pose2& pose, double width, double depth, Tone tone) {
        const double c = std::cos(pose.rotation), s = std::sin(pose.rotation);
        const Vec at = place(pose.position), half{width*scale_/2,depth*scale_/2};
        fill(at,std::hypot(half.x,half.z),tone,[&](Vec p) {
            const Vec q = rotate(p,c,-s);
            return std::abs(q.x) <= half.x && std::abs(q.z) <= half.z;
        });
    }

    void disc(Vec at, double radius, Tone tone) {
        fill(at,radius,tone,[&](Vec p) { return p.x*p.x+p.z*p.z <= radius*radius; });
    }

    void stroke(const Path& points, double width, Tone tone, double alpha = 1) {
        for (std::size_t i=1;i<points.size();++i) {
            const Vec a = points[i-1], d{points[i].x-a.x,points[i].z-a.z};
            const double length2 = std::max(1e-9,d.x*d.x+d.z*d.z);
            each({std::min(a.x,a.x+d.x),std::min(a.z,a.z+d.z)},{std::max(a.x,a.x+d.x),std::max(a.z,a.z+d.z)},width/2+1,
                 [&](std::size_t i, Vec p) {
                const Vec q{p.x-a.x,p.z-a.z};
                const double t = std::clamp((q.x*d.x+q.z*d.z)/length2,0.,1.);
                const double share = std::clamp(width/2+.5-std::hypot(q.x-t*d.x,q.z-t*d.z),0.,1.);
                coverage_[i] = std::max(coverage_[i],static_cast<unsigned char>(std::lround(255*share)));
            });
        }
        for (std::size_t i=0;i<coverage_.size();++i) {
            if (coverage_[i]) blend(i,tone,alpha*coverage_[i]/255);
            coverage_[i] = 0;
        }
    }

    DecodedImage finish() { return std::move(image_); }

private:
    double scale_;
    Vec center_;
    DecodedImage image_;
    std::vector<unsigned char> coverage_;

    // Clip before integer conversion, including objects outside the tile.
    template<class Visit>
    void each(Vec low, Vec high, double reach, Visit&& visit) {
        const auto [width,height] = image_.size;
        auto clip = [](double x, int end) { return int(std::clamp(x,0.,double(end))); };
        const int x0 = clip(low.x-reach,width), x1 = clip(high.x+reach+1,width);
        const int y0 = clip(low.z-reach,height), y1 = clip(high.z+reach+1,height);
        for (int y=y0;y<y1;++y)
            for (int x=x0;x<x1;++x) visit(std::size_t(y)*width+x,Vec{x+.5,y+.5});
    }

    // Take sixteen samples in every pixel, relative to the center of the shape.
    template<class Inside>
    void fill(Vec at, double reach, Tone tone, Inside&& inside) {
        // A footprint or a contact disc visits each pixel only once. Avoid
        // scanning the entire coverage buffer for every small mark.
        each(at,at,reach,[&](std::size_t i, Vec p) {
            int hits = 0;
            for (double v : {-.375,-.125,.125,.375})
                for (double u : {-.375,-.125,.125,.375}) hits += inside(Vec{p.x+u-at.x,p.z+v-at.z});
            if (hits) blend(i,tone,hits/16.);
        });
    }

    void blend(std::size_t i, Tone tone, double share) {
        const int channels[] = {tone.r,tone.g,tone.b};
        for (int c=0;c<3;++c) {
            auto& value = image_.rgb[3*i+c];
            value = static_cast<unsigned char>(std::lround(value+share*(channels[c]-value)));
        }
    }
};

// The chassis with its nose marked.
std::vector<Path> car(const Drawing& plan, const VehiclePose& pose, double scale) {
    const double l = body_half_length*scale, w = body_half_width*scale;
    auto at = [&](double ahead, double left) {
        const Vec d = pose.direction;
        return plan.place({pose.position.x+ahead*d.x+left*d.z,pose.position.z+ahead*d.z-left*d.x});
    };
    return {{at(l,w),at(-l,w),at(-l,-w),at(l,-w),at(l,w)},{at(.25*l,.55*w),at(.75*l,0),at(.25*l,-.55*w)}};
}

Path visible(const Drawing& plan, const Path& path) {
    auto points = thin_path(path,.75/plan.scale());
    for (auto& p : points) p = plan.place(p);
    return points;
}
}

PlanView plan_view(const std::vector<const Path*>& paths, double car_length, ImageSize size) {
    Vec low = paths.at(0)->at(0), high = low;
    for (const auto* path : paths)
        for (const auto& p : *path) {
            low = {std::min(low.x,p.x),std::min(low.z,p.z)};
            high = {std::max(high.x,p.x),std::max(high.z,p.z)};
        }
    const double space = 2*1.25*car_length, aspect = double(size.width)/size.height;
    return {{(low.x+high.x)/2,(low.z+high.z)/2},
            std::max({6*car_length,high.x-low.x+space,(high.z-low.z+space)*aspect})};
}

DecodedImage draw_floor_plan(const World& start, const std::vector<PlanDrive>& drives, PlanView view, ImageSize size) {
    if (!(view.width > 0) || !std::isfinite(view.width)) throw std::invalid_argument("A floor plan needs a width");
    Drawing plan(view,size);
    const auto& map = *start.configuration.map;
    plan.box({},map.columns,map.rows,ground);
    if (const auto& raised = map.raised_floor) plan.box(raised->pose,2*raised->half_extent,2*raised->half_extent,pad);
    for (bool blocking : {false,true})
        footprints(start,[&](const Pose2& pose, const CollisionBox& shape, bool blocks) {
            if (blocks != blocking) return;
            const auto tone = blocks ? solid : overhead;
            if (shape.circular) plan.disc(plan.place(pose.position),shape.width*plan.scale()/2,tone);
            else plan.box(pose,shape.width,shape.depth,tone);
        });

    const double scale = body_scale(start);
    for (const auto& line : car(plan,start.pose,scale)) plan.stroke(line,1.2,tones::light,.8);
    for (std::size_t i=0;i<drives.size();++i) {
        const auto& drive = drives[i];
        plan.stroke(visible(plan,drive.path),i ? 2 : 6,drive.tone,i ? 1 : .5);
        if (drive.outlined) for (const auto& line : car(plan,drive.end,scale)) plan.stroke(line,1.4,drive.tone);
    }
    // Contacts go last, so that no other path can hide them.
    for (const auto& drive : drives)
        for (auto step : drive.contacts) {
            const auto at = plan.place(drive.path.at(step));
            plan.disc(at,4.5,outside);
            plan.disc(at,3,tones::coral);
        }
    return plan.finish();
}
}
