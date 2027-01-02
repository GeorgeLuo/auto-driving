#pragma once
#include "lab/floor_plan.hpp"
#include "lab/lettering.hpp"
#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

namespace sim::lab {
// Coverage collects before it is blended once, so that the joints of a path
// and the corners of an outline never show.
class PlanDrawing {
public:
    PlanDrawing(PlanView view, ImageSize size, Tone ground)
        : PlanDrawing(view,{size,std::vector<unsigned char>(std::size_t(size.width)*size.height*3)}) {
        for (std::size_t i=0;i<coverage_.size();++i) blend(i,ground,1);
    }
    // On top of a picture that shows this part of the map.
    PlanDrawing(PlanView view, DecodedImage picture) : scale_(picture.size.width/view.width), center_(view.center),
        image_(std::move(picture)), coverage_(std::size_t(image_.size.width)*image_.size.height) {}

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

    // Pixels, for lettering and its background.
    void shade(Vec low, Vec high, Tone tone, double alpha) {
        each(low,high,0,[&](std::size_t i, Vec) { blend(i,tone,alpha); });
    }
    void text(Vec at, std::string_view text, int size, Tone tone) {
        for (char c : text) {
            const auto letter = draw_letter(c,size);
            for (int y=0;y<letter.height;++y)
                for (int x=0;x<letter.width;++x) {
                    const int u = int(at.x)-2+x, v = int(at.z)-2+y;
                    if (u < 0 || v < 0 || u >= image_.size.width || v >= image_.size.height) continue;
                    blend(std::size_t(v)*image_.size.width+u,tone,letter.coverage[y*letter.width+x]/255.);
                }
            at.x += letter.advance;
        }
    }
    static int measure(std::string_view text, int size) {
        int width = 0;
        for (char c : text) width += draw_letter(c,size).advance;
        return width;
    }

    // The chassis with its nose marked.
    std::vector<std::vector<Vec>> car(const VehiclePose& pose, double scale) const {
        const double l = body_half_length*scale, w = body_half_width*scale;
        auto at = [&](double ahead, double left) {
            const Vec d = pose.direction;
            return place({pose.position.x+ahead*d.x+left*d.z,pose.position.z+ahead*d.z-left*d.x});
        };
        return {{at(l,w),at(-l,w),at(-l,-w),at(l,-w),at(l,w)},{at(.25*l,.55*w),at(.75*l,0),at(.25*l,-.55*w)}};
    }

    void disc(Vec at, double radius, Tone tone) {
        fill(at,radius,tone,[&](Vec p) { return p.x*p.x+p.z*p.z <= radius*radius; });
    }

    void stroke(const std::vector<Vec>& points, double width, Tone tone, double alpha = 1) {
        for (std::size_t i=1;i<points.size();++i) {
            const Vec a = points[i-1], d{points[i].x-a.x,points[i].z-a.z};
            const double length2 = std::max(1e-9,d.x*d.x+d.z*d.z);
            each({std::min(a.x,a.x+d.x),std::min(a.z,a.z+d.z)},{std::max(a.x,a.x+d.x),std::max(a.z,a.z+d.z)},width/2+1,
                 [&](std::size_t i, Vec p) {
                const Vec q{p.x-a.x,p.z-a.z};
                const double t = std::clamp((q.x*d.x+q.z*d.z)/length2,0.,1.);
                const double share = std::clamp(width/2+.5-std::hypot(q.x-t*d.x,q.z-t*d.z),0.,1.);
                const auto value = static_cast<unsigned char>(std::lround(255*share));
                if (value && !coverage_[i]) touched_.push_back(i);
                coverage_[i] = std::max(coverage_[i],value);
            });
        }
        // A detailed plan can have hundreds of tiny outlines. Blend each
        // covered pixel once without scanning the whole image for each path.
        for (auto i : touched_) {
            blend(i,tone,alpha*coverage_[i]/255);
            coverage_[i] = 0;
        }
        touched_.clear();
    }

    DecodedImage finish() { return std::move(image_); }

private:
    double scale_;
    Vec center_;
    DecodedImage image_;
    std::vector<unsigned char> coverage_;
    std::vector<std::size_t> touched_;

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
}
