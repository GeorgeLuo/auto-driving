#include "render/software/finish.hpp"
#include "core/light.hpp"
#include "core/noise.hpp"

namespace sim::software {
namespace {
double fraction(double x) { return x-std::floor(x); }
double wave(double x) { return 1-std::abs(2*fraction(x)-1); }
double smooth(double t) { return t*t*(3-2*t); }
double mix(double a, double b, double t) { return a+(b-a)*t; }
double step(double low, double high, double x) { return smooth(std::clamp((x-low)/(high-low),0.,1.)); }

// What is left of a pattern after averaging it over a pixel that spans the
// given number of its cells. A rational fit of exp(-.32 x^2), zero past 3.
double contrast(double cells) {
    if (cells >= 3) return 0;
    const double q = cells*cells, t = 1-q/9;
    return t*t/(1+.1*q);
}

// Random values on a lattice that repeats after 256 cells. Materials read a
// great many of them, and a table is much cheaper than a hash.
struct Lattice {
    std::array<unsigned char,65536> value;
    Lattice() { for (uint32_t i=0;i<value.size();++i) value[i] = static_cast<unsigned char>(noise(i&255,i>>8,90210)>>12); }
};
const Lattice lattice;

double cell(double x, double y, uint32_t seed) {
    return (noise(uint32_t(int64_t(std::floor(x))),uint32_t(int64_t(std::floor(y))),seed)&255)/255.-.5;
}

// Blend the four cell values around a point, centred on zero.
double ripple(double x, double y, uint32_t seed) {
    int64_t i = int64_t(x), j = int64_t(y);
    i -= x < double(i);
    j -= y < double(j);
    const double u = smooth(x-double(i)), v = smooth(y-double(j));
    const uint32_t shift = (seed+1)*2654435761u, a = uint32_t(i)+(shift>>24), b = uint32_t(j)+(shift>>16);
    const unsigned char *low = lattice.value.data()+((b&255)<<8), *high = lattice.value.data()+(((b+1)&255)<<8);
    const uint32_t left = a&255, right = (a+1)&255;
    return mix(mix(low[left],low[right],u),mix(high[left],high[right],u),v)*(1/255.)-.5;
}

// Octaves of ripple down to the pixel, centred on zero.
double grit(double x, double y, uint32_t seed, double cells) {
    constexpr double amplitudes[] = {.5,.75,1,1.1};
    double value = 0;
    for (int octave=0;octave<4 && cells<3;++octave) {
        value += amplitudes[octave]*contrast(cells)*ripple(x,y,seed+1013*octave);
        x = 2.2*x+.37;
        y = 2.2*y+.71;
        cells *= 2.2;
    }
    return value;
}

// Coverage of a line of the given width, seen by a pixel of the given size.
double line(double distance, double width, double size) {
    const double reach = (width+size)/2;
    return std::max(0.,1-std::abs(distance)/reach)*std::min(1.,1.6*width/(width+size));
}

// Coverage of a rectangle around the origin with softened borders.
double panel(double u, double v, double half_u, double half_v, double size) {
    const double soft = std::max(size,.0004);
    return std::clamp((half_u-std::abs(u))/soft+.5,0.,1.)*std::clamp((half_v-std::abs(v))/soft+.5,0.,1.);
}

// A face of a part with its long side first. Edge is the distance to the
// nearest border, or large on curved shapes.
struct Face {
    double along, across, edge = 1;
    double length = 0, width = 0;
    bool end = false;    // cut across the long axis of the part
    bool upright = false, top = false, flat = false;
};

Face face_of(const VisualPart& part, Vec3 p, Vec3 n) {
    Face face{};
    const double y = p.y;
    if (part.shape == Shape::cylinder && std::abs(n.y) < .5) {
        const double radius = (part.width+part.depth)/4, angle = std::atan2(p.z,p.x)*radius;
        // The rim of a table top follows its edge. A post follows its axis.
        const bool rim = part.height < radius;
        face.along = rim ? angle : y;
        face.across = rim ? y : angle;
        face.length = rim ? 2*pi*radius : part.height;
        face.width = rim ? part.height : 2*pi*radius;
        face.edge = std::min(y,part.height-y);
        face.upright = true;
        return face;
    }
    const double size[3]{part.width,part.height,part.depth}, at[3]{p.x,y-part.height/2,p.z};
    const double facing[3]{std::abs(n.x),std::abs(n.y),std::abs(n.z)};
    const int axis = facing[1] >= facing[0] && facing[1] >= facing[2] ? 1 : facing[0] > facing[2] ? 0 : 2;
    int a = axis == 0 ? 2 : 0, b = axis == 1 ? 2 : 1;
    if (size[b] > size[a]) std::swap(a,b);
    face.along = at[a];
    face.across = at[b];
    face.length = size[a];
    face.width = size[b];
    face.end = size[axis] > size[a];
    face.upright = axis != 1;
    face.top = axis == 1 && n.y > 0;
    if (part.shape == Shape::box || part.shape == Shape::strip) {
        face.flat = true;
        face.edge = std::min(size[a]/2-std::abs(at[a]),size[b]/2-std::abs(at[b]));
    } else if (part.shape == Shape::cylinder) {
        const double radius = std::hypot(p.x/(part.width/2),p.z/(part.depth/2));
        face.edge = (1-radius)*std::min(part.width,part.depth)/2;
    }
    return face;
}

int texel_index(double coordinate, int size, TextureWrap wrap) {
    switch (wrap) {
    case TextureWrap::repeat: coordinate = fraction(coordinate); break;
    case TextureWrap::clamp: coordinate = std::clamp(coordinate,0.,1.); break;
    case TextureWrap::mirror: coordinate = wave(coordinate*.5); break;
    }
    return std::min(static_cast<int>(coordinate*size),size-1);
}

std::array<double,3> sample_image(const Texture& texture, UV uv) {
    // Blend the four nearest texels, as a lens never sees their corners.
    const auto& image = *texture.image;
    const double u = uv.u/texture.scale*image.width-.5, v = uv.v/texture.scale*image.height-.5;
    std::array<double,3> color{};
    for (int j=0;j<2;++j) for (int i=0;i<2;++i) {
        const double weight = (i ? fraction(u) : 1-fraction(u))*(j ? fraction(v) : 1-fraction(v));
        const int x = texel_index((std::floor(u)+i+.5)/image.width,image.width,texture.wrap_u);
        const int y = texel_index((std::floor(v)+j+.5)/image.height,image.height,texture.wrap_v);
        for (int c=0;c<3;++c) color[c] += weight*image.rgb[(size_t(y)*image.width+x)*3+c]/255.;
    }
    return color;
}

// Accumulates one look in display codes. Shade keeps the hue, and a darker
// value of an organic material also turns a little warmer.
struct Paint {
    std::array<double,3> color;
    Vec3 tilt{};
    double value = 1, warmth = 0, gloss = 0;
    void cover(const std::array<double,3>& other, double amount) {
        for (int i=0;i<3;++i) color[i] = mix(color[i],other[i],amount);
    }
};

// Relief from a height field along the two axes of a face. The offset spans
// at least a pixel, which also removes relief too fine to see.
template<class Height>
void emboss(Paint& paint, double along, double across, Vec3 normal, const VisualPart* part, double depth, double size, Height&& height) {
    const double d = std::max(size,.002), here = height(along,across);
    const double a = depth*(height(along+d,across)-here)/d, b = depth*(height(along,across+d)-here)/d;
    // Recover the same axes that face_of chose.
    Vec3 first{1,0,0}, second{0,0,1};
    if (part) {
        const bool up = std::abs(normal.y) >= std::abs(normal.x) && std::abs(normal.y) >= std::abs(normal.z);
        const bool side = std::abs(normal.x) > std::abs(normal.z);
        first = !up && side ? Vec3{0,0,1} : Vec3{1,0,0};
        second = up ? Vec3{0,0,1} : Vec3{0,1,0};
        const double size_a = !up && side ? part->depth : part->width, size_b = up ? part->depth : part->height;
        if (size_b > size_a) std::swap(first,second);
    }
    paint.tilt = paint.tilt-first*a-second*b;
}

void wood(Paint& paint, const Face& f, uint32_t seed, double strength, double size) {
    const double tone = .07*cell(f.length*977,f.width*977,seed+5);
    if (f.end) {
        const double ring = std::hypot(f.along+.03,f.across+.05)*70;
        paint.value *= 1+strength*(tone-.16+.16*contrast(140*size)*(wave(ring)-.5)+.12*grit(f.along*160,f.across*160,seed,160*size));
        paint.warmth = .25;
        return;
    }
    // Wide horizontal panels are glued up from boards.
    double across = f.across, board = 0, joint = 0;
    if (!f.upright && f.width > .3) {
        const double row = across/.13+.5;
        board = .11*cell(row,0,seed+6);
        joint = line((row-std::round(row))*.13,.0016,size);
        seed += uint32_t(int64_t(std::floor(row))+64)*31u;
    }
    const double bend = ripple(f.along*1.3,across*5,seed);
    const double figure = across*21+2.6*bend+.5*ripple(f.along*4,across*16,seed+1);
    const double late = wave(figure), fade = contrast(42*size);
    const double fibre = grit(f.along*9,across*150,seed+2,150*size);
    const double pore = contrast(380*size) > 0 ? contrast(380*size)*step(.24,.42,ripple(f.along*26,across*380,seed+3)) : 0;
    paint.value *= 1+strength*(tone+board+.13*fade*(.55-late*late*late)+.17*fibre-.24*pore-.38*joint);
    paint.warmth = .2*strength;
}

void leather(Paint& paint, const Face& f, uint32_t seed, double size, Vec3 normal, const VisualPart* part) {
    auto fold = [&](double a, double b) { return ripple(a*6,b*6,seed)+.5*ripple(a*14+3,b*14,seed+1); };
    const double crease = step(.90,1,1-std::abs(fold(f.along,f.across))*7)*step(.02,.25,ripple(f.along*4+9,f.across*4,seed+4))*contrast(40*size);
    const double pebble = grit(f.along*210,f.across*210,seed+2,210*size);
    double wear = .10*(1-step(0,.02,f.edge)), stitch = 0;
    if (f.flat && f.width > .1) {
        // A welt around each panel with a row of stitches inside it.
        const double inset = f.edge-.016, run = std::abs(f.along) > f.length/2-.03 ? f.across : f.along;
        stitch = line(inset,.003,size);
        const double thread = line(inset-.006,.0016,size)*step(.3,.5,wave(run/.011));
        paint.value *= 1-.42*stitch;
        paint.cover({228,196,150},.55*thread);
    }
    paint.value *= 1+wear+.16*pebble-.13*crease+.10*ripple(f.along*2.3,f.across*2.3,seed+3);
    paint.warmth = .15;
    emboss(paint,f.along,f.across,normal,part,.020,size,fold);
}

void fabric(Paint& paint, const Face& f, uint32_t seed, double scale, double strength, double size, Vec3 normal, const VisualPart* part) {
    const double a = f.along/scale, b = f.across/scale, s = size/scale;
    const double warp = a*104, weft = b*110;
    const bool over = fraction((std::floor(warp)+std::floor(weft))*.5) == 0;
    const double yarn = contrast(150*s)*(wave(over ? warp : weft)-.5);
    const double heather = grit(a*60,b*60,seed,60*s), slub = contrast(90*s)*ripple(a*7,b*90,seed+1);
    paint.value *= 1+strength*(.26*yarn+.20*heather+.10*slub)+.08*ripple(f.along*3,f.across*3,seed+2)-.10*(1-step(0,.006,f.edge));
    if (f.width > .12)
        emboss(paint,f.along,f.across,normal,part,.016,size,[&](double x, double y) { return ripple(x*5,y*5,seed+3)+.4*ripple(x*13,y*13,seed+4); });
}

void quilt(Paint& paint, const Face& f, uint32_t seed, double size, Vec3 normal, const VisualPart* part) {
    const double grain = grit(f.along*120,f.across*120,seed,120*size), cloth = ripple(f.along*2.5,f.across*2.5,seed+1);
    if (f.upright || f.width < .2) {
        // Hem and piping on the sides of the cover.
        const double hem = line(f.edge-.018,.003,size), fold = ripple(f.along*9,f.across*2.5,seed+2);
        paint.value *= 1+.10*grain+.05*cloth-.20*hem;
        if (f.width > .05)
            emboss(paint,f.along,f.across,normal,part,.012,size,[&](double x, double y) { return ripple(x*9,y*2.5,seed+2); });
        paint.value *= 1+.10*fold;
        return;
    }
    // Stitched channels with puffed cloth between them.
    constexpr double pitch = .12;
    auto puff = [&](double a, double b) {
        const double x = 2*fraction(a/pitch+.03*ripple(b*6,a*2,seed+3))-1, y = 2*fraction(b/(2*pitch))-1;
        return (1-x*x*x*x)*(1-std::pow(y,8));
    };
    const double low = 1-puff(f.along,f.across);
    paint.value *= 1+.12*grain+.06*cloth-.22*low*low;
    emboss(paint,f.along,f.across,normal,part,.010,size,puff);
}

// Shipping cartons. Tape, a label and handling marks scale with the box and
// appear only where a closed box has room for them.
void cardboard(Paint& paint, const Face& f, const VisualPart* part, Vec3 p, Vec3 normal, uint32_t seed, double size) {
    const double fleck = grit(f.along*70,f.across*260,seed,230*size), flute = contrast(170*size)*(wave(f.across*85)-.5);
    const double scuff = step(.20,.42,ripple(f.along*5,f.across*13,seed+1))*(.6+.8*ripple(f.along*60,f.across*60,seed+2));
    paint.value *= 1+.15*fleck+.05*flute+.10*ripple(f.along*3,f.across*3,seed+3)+.06*scuff;
    if (!part || !f.flat) return;
    // Cut edges show pale fibre, with a few crushed spots.
    const double thick = std::min({part->width,part->height,part->depth}), rub = 1-step(0,std::min(.007,.3*thick),f.edge);
    paint.value *= 1+rub*(.16+.3*ripple(f.along*30,f.across*30,seed+4));
    if (thick < .08) return;
    const bool long_x = part->width >= part->depth;
    const double run = long_x ? p.x : p.z, across = long_x ? p.z : p.x;
    const double short_side = std::min(part->width,part->depth), tape = std::clamp(.13*short_side,.018,.06);
    double strip = 0;
    if (f.top) {
        strip = panel(across,run,tape/2,1e3,size);
        paint.value *= 1-.5*line(across,.003,size);
    } else if (f.upright && std::abs(long_x ? normal.x : normal.z) > .5) {
        strip = panel(across,part->height-p.y,tape/2,1.6*tape,size);
    }
    if (strip > 0) {
        paint.cover({196,158,104},.62*strip);
        paint.gloss = mix(paint.gloss,.30,strip);
        return;
    }
    if (!f.upright || std::abs(long_x ? normal.z : normal.x) < .5) return;
    const double wide = long_x ? part->width : part->depth, high = part->height;
    const bool front = (long_x ? normal.z : normal.x) > 0;
    const double x = front == long_x ? run : -run, y = p.y; // reads left to right
    const double unit = std::min(wide,1.5*high);
    if (front == (cell(seed,wide*991,7) > 0)) {
        // An address label with a heading, lines of text and a bar code.
        const double w = std::clamp(.30*unit,.03,.20), h = .68*w, u = x+.24*wide, v = y-.58*high;
        const double paper = panel(u,v,w/2,h/2,size);
        if (paper <= 0) return;
        paint.cover({226,224,216},paper);
        const double s = size/w, a = u/w, b = v/h;
        double ink = panel(a+.22,b-.33,.20,.055,s);
        for (int i=0;i<3;++i) ink = std::max(ink,.8*panel(a+.18+.03*i,b-.14+.09*i,.24-.03*i,.014,s));
        if (std::abs(a-.02) < .42 && b < -.16 && b > -.42)
            ink = std::max(ink,contrast(70*s) > 0 ? .5+contrast(70*s)*(cell(a*64,0,seed+9) > -.08 ? .5 : -.5) : .5);
        ink = std::max(ink,panel(a-.32,b-.22,.10,.14,s)*(cell(a*40,b*28,seed+10) > 0 ? 1 : .2));
        paint.cover({44,42,42},.88*ink*paper);
        return;
    }
    // Two arrows over a bar, the usual way-up mark.
    const double mark = std::clamp(.16*unit,.018,.11), v = (y-.62*high)/mark;
    for (double side : {-.55,.55}) {
        const double u = (x-.26*wide)/mark-side, s = size/mark;
        double ink = panel(u,v+.15,.11,.35,s);
        if (v > .1 && v < .65) ink = std::max(ink,std::clamp((.34-std::abs(u)-(v-.1)*.62)/std::max(s,.02)+.5,0.,1.));
        paint.cover({72,54,40},.75*ink);
    }
    paint.cover({72,54,40},.75*panel((x-.26*wide)/mark,v+.66,1.02,.05,size/mark));
}

void concrete(Paint& paint, double x, double z, uint32_t seed, double size, Vec3 spread) {
    const double cloud = ripple(x*1.1,z*1.1,seed)+.6*ripple(x*2.7,z*2.7,seed+1);
    const double speck = grit(x*75,z*75,seed+2,75*size);
    const double stone = contrast(270*size) > 0 ? contrast(270*size)*ripple(x*270,z*270,seed+3) : 0;
    // Saw cuts, and patches rubbed smooth by traffic.
    constexpr double bay = 1.5;
    const double cut = std::max(line((x/bay-std::round(x/bay))*bay,.007,spread.x),line((z/bay-std::round(z/bay))*bay,.007,spread.z));
    const double rubbed = step(.16,.40,ripple(x*.9,z*2.1,seed+8));
    paint.value *= 1+.13*cloud+.075*speck+.10*stone-.36*cut-.07*rubbed;
    paint.gloss *= 1+.7*cloud+.5*rubbed;
}

void carpet(Paint& paint, double x, double z, uint32_t seed, double size, double scale, double strength) {
    // Tufts catch the light and the gaps between them fall into shadow, so
    // the dark side of the pattern is the deeper one. They stay a few
    // millimetres wide however large the scale of the pattern is.
    const double tufts = std::max(260/scale,300.), a = x*tufts, b = z*tufts, cells = tufts*size;
    const double tuft = contrast(cells)*ripple(a,b,seed+1), yarn = contrast(2.3*cells)*ripple(2.3*a+.4,2.3*b,seed+4);
    const double pile = tuft+yarn, clump = contrast(.3*cells)*ripple(.3*a,.3*b,seed+2);
    const double lay = ripple(x*6/scale,z*6/scale,seed)+.5*ripple(x*17/scale,z*17/scale,seed+3);
    paint.value *= mix(1,.97+pile*(pile < 0 ? .54 : .38)+.10*clump+.05*lay,strength);
}

void oak(Paint& paint, double u, double v, uint32_t seed, double size, double size_u, double size_v) {
    // Rift-sawn planks. End joints, tone and figure change on each board.
    const double row = u*5.6, cut = v*.61+cell(row,0,seed)+.5;
    const uint32_t board = seed+uint32_t((cell(row,cut,seed+1)+.5)*255);
    const double bend = ripple(u*10,v*2.8,board), tone = cell(row,cut,seed+2);
    const double grain = grit(u*150+7*bend,v*7,board+1,150*size);
    const double ring = contrast(70*size)*(wave(35*u+3.4*bend+.7*ripple(u*30,v*9,board+2))-.5);
    const double pore = contrast(430*size) > 0 ? contrast(430*size)*step(.22,.42,ripple(u*430,v*13,board+3)) : 0;
    // The nearest joint in world units, with the worn arris beside it.
    const double side = (.5-std::abs(fraction(row)-.5))/5.6, butt = (.5-std::abs(fraction(cut)-.5))/.61;
    const double joint = std::max(line(side,.005,size_u),line(butt,.005,size_v));
    const double arris = line(side-.0055,.004,size_u)+line(butt-.0055,.004,size_v);
    // About one board in five has a knot.
    double knot = 0;
    if (cell(row,cut,seed+4) > .3) {
        const double a = (fraction(row)-.5-.2*cell(row,cut,seed+5))/5.6, b = (fraction(cut)-.5-.5*cell(row,cut,seed+6))/.61;
        const double r = std::hypot(a,b*.45)/.016;
        if (r < 3) knot = std::max(1-step(.5,1.2,r),contrast(size/.008)*.35*(1-step(1.5,3,r))*wave(r*1.6));
    }
    paint.value *= (.85+.22*tone+.17*grain+.13*ring+.10*bend-.10*pore-.45*knot)*(1-.72*joint)*(1+.10*arris);
    paint.warmth = .22;
    paint.gloss *= (1+.5*tone+.4*bend)*(1-.8*joint)*(1-.5*knot);
}

void brick(Paint& paint, double u, double v, uint32_t seed, double size, double size_u, double size_v, const VisualPart* part, Vec3 normal) {
    const double course = v*12.5, along = u*4.25+.5*std::floor(course);
    // Distance into the brick from its mortar, in world units.
    auto inside = [](double a, double b) {
        const double c = b*12.5, l = a*4.25+.5*std::floor(c);
        return std::min((.5-std::abs(fraction(c)-.5))/12.5,(.5-std::abs(fraction(l)-.5))/4.25);
    };
    // Each direction blurs to its mean once a pixel spans several joints.
    const double rough = .0012*ripple(u*90,v*90,seed+2);
    auto mortar = [&](double count, double at, double reach) {
        const double half = .0048, edge = (.5-std::abs(fraction(at)-.5))/count+rough;
        const double share = std::clamp((half-edge)/std::max(reach,.002)+.5,0.,1.);
        return mix(share,2*half*count,step(.25/count,.7/count,reach));
    };
    const double share = std::max(mortar(12.5,course,size_v),mortar(4.25,along,size_u));
    const double speck = grit(u*125,v*125,seed+2,125*size), patch = ripple(u*24,v*24,seed+1)*contrast(24*size);
    const double tone = cell(along,course,seed), burnt = cell(along,course,seed+3) > .36 ? .22 : 0;
    paint.value *= 1+.34*tone-burnt+.26*speck+.18*patch;
    paint.cover({172*(1+.3*speck),164*(1+.3*speck),150*(1+.3*speck)},share);
    if (size < .02)
        emboss(paint,u,v,normal,part,1,size,[&](double a, double b) { return .006*step(0,.010,inside(a,b)); });
}

void painted(Paint& paint, const Face& f, const VisualPart* part, Vec3 p, uint32_t seed, double size) {
    // Roller stipple, slow unevenness and a little dust near the floor.
    paint.value *= 1+.035*grit(f.along*95,f.across*95,seed,95*size)+.030*ripple(f.along*1.2,f.across*1.2,seed+1);
    const double height = p.y+(part ? part->offset.y : 0);
    if (f.upright && height < .2) paint.value *= 1-.05*(1-height/.2);
}

Finish resolve(const Material& material, const VisualPart* part) {
    // The course colour also paints round drums, which are moulded.
    if (material.finish == Finish::cardboard && part && part->shape != Shape::box) return Finish::plastic;
    return material.finish;
}
}

double gloss_of(const Material& material) {
    if (material.emission > 0) return 0;
    if (material.gloss >= 0) return material.gloss;
    switch (material.texture.kind) {
    case TextureKind::leather: return .22;
    case TextureKind::wood: return std::max(.10,material.specular);
    case TextureKind::oak: case TextureKind::floorboards: return .34;
    case TextureKind::none: return std::max(.06,material.specular);
    default: return material.specular;
    }
}

double soft_radius(const VisualPart& part, const Material& material) {
    if (part.shape != Shape::box) return 0;
    const double thin = std::min({part.width,part.height,part.depth});
    const bool cushion = material.finish == Finish::quilt || material.texture.kind == TextureKind::leather ||
                         material.texture.kind == TextureKind::fabric;
    // Anything thinner is a cover, a strap or a cloth-bound book. Books also
    // stand upright, where padding is thicker.
    const bool flat = part.height <= thin;
    return std::max(part.edge_radius,cushion && thin > (flat ? .065 : .1) ? std::min(.38*thin,.045) : 0.);
}

double sheen_of(const Material& material) {
    const bool cloth = material.finish == Finish::quilt || (material.finish == Finish::automatic && material.texture.kind == TextureKind::fabric);
    return cloth ? .10 : 0;
}

bool has_joints(const Material& material) {
    return material.finish == Finish::concrete || (material.finish == Finish::automatic &&
        (material.texture.kind == TextureKind::oak || material.texture.kind == TextureKind::floorboards ||
         material.texture.kind == TextureKind::brick));
}

Look finish(const Material& material, const std::array<int,3>& base, const VisualPart* part,
            Vec3 local, Vec3 normal, UV uv, double footprint, Vec3 spread) {
    const auto& texture = material.texture;
    Paint paint{{double(base[0]),double(base[1]),double(base[2])}};
    paint.gloss = gloss_of(material);
    const double size = std::max(footprint,1e-6);
    Look look{};
    if (material.emission > 0) {
        for (int i=0;i<3;++i) look.albedo[i] = scene_light(paint.color[i],false);
        return look;
    }
    const uint32_t seed = texture.seed;
    const double scale = texture.scale;
    const Face f = part ? face_of(*part,local,normal) : Face{local.x,local.z,1,0,0,false,false,true};
    switch (resolve(material,part)) {
    case Finish::cardboard: cardboard(paint,f,part,local,normal,seed+uint32_t(part ? part->width*9973 : 0),size); break;
    case Finish::concrete: concrete(paint,f.along,f.across,seed,size,spread); break;
    case Finish::paint: painted(paint,f,part,local,seed,size); break;
    case Finish::quilt: quilt(paint,f,seed,size,normal,part); break;
    case Finish::metal:
        paint.value *= 1+.14*grit(f.along*260,f.across*260,seed,260*size)+.55*(1-step(0,.004,f.edge));
        break;
    case Finish::plastic: {
        const double scratch = step(.30,.44,ripple(f.along*5,f.across*150,seed))*contrast(150*size);
        paint.value *= 1+.05*grit(f.along*40,f.across*40,seed+1,40*size)+.07*scratch-.05*step(.15,.4,ripple(f.along*4,f.across*4,seed+2))+
                       .16*(1-step(0,.006,f.edge));
        paint.gloss *= 1-.5*scratch;
        break;
    }
    case Finish::laminate:
        paint.value *= 1+.02*grit(f.along*50,f.across*50,seed,50*size)+.02*ripple(f.along*2,f.across*2,seed+1)-.12*(1-step(0,.003,f.edge));
        break;
    case Finish::leaf: {
        // A pale midrib with side veins running towards the tip.
        const double rib = line(f.across,.0035,size), vein = contrast(120*size)*(wave(f.along*34+std::abs(f.across)*46)-.5);
        paint.value *= 1+.30*rib+.13*vein+.16*ripple(f.along*7,f.across*16,seed)-.16*(1-step(0,.006,f.edge));
        break;
    }
    case Finish::pages:
        if (std::min(f.length,f.width) < .07) paint.value *= 1+contrast(330*size)*.20*ripple(f.along*3,f.across*330,seed)-.05;
        else paint.value *= 1+.03*grit(f.along*30,f.across*30,seed,30*size);
        break;
    case Finish::automatic:
        switch (texture.kind) {
        case TextureKind::none:
            paint.value *= 1+.05*grit(f.along*60,f.across*60,seed,60*size)+.03*ripple(f.along*2,f.across*2,seed+1)-
                           .08*(1-step(0,.003,f.edge));
            break;
        case TextureKind::grain: paint.value *= 1+.16*grit(f.along*80/scale,f.across*80/scale,seed,80*size/scale); break;
        case TextureKind::carpet: carpet(paint,f.along,f.across,seed,size,scale,texture.strength); break;
        case TextureKind::wood: wood(paint,f,seed,std::min(1.,texture.strength+.1),size); break;
        case TextureKind::leather: leather(paint,f,seed,size,normal,part); break;
        case TextureKind::fabric: fabric(paint,f,seed,scale,texture.strength,size,normal,part); break;
        case TextureKind::cardboard: cardboard(paint,f,part,local,normal,seed,size); break;
        case TextureKind::oak: oak(paint,f.along/scale,f.across/scale,seed,size/scale,spread.x/scale,spread.z/scale); break;
        case TextureKind::floorboards: oak(paint,f.along/scale*1.07,f.across/scale*1.6,seed,size/scale,spread.x/scale,spread.z/scale); break;
        case TextureKind::brick: {
            const bool side = std::abs(normal.x) > std::abs(normal.z);
            brick(paint,(side ? local.z : local.x)/scale,local.y/scale,seed,size/scale,(side ? spread.z : spread.x)/scale,spread.y/scale,part,normal);
            break;
        }
        case TextureKind::plaster:
            paint.value *= 1+.10*ripple(f.along*2/scale,f.across*2/scale,seed)+.10*grit(f.along*70/scale,f.across*70/scale,seed+1,70*size/scale);
            break;
        case TextureKind::image: {
            const auto texel = sample_image(texture,uv);
            for (int i=0;i<3;++i) paint.color[i] *= texel[i];
            // Printed rugs lie flat on the floor and have a short pile.
            if (part && part->height < .02 && f.top) paint.value *= 1+.42*grit(f.along*170,f.across*170,seed,170*size);
            break;
        }
        case TextureKind::patterned_rug: {
            const double edge = std::min({uv.u,1-uv.u,uv.v,1-uv.v}), phase = cell(0,0,seed)+.5;
            const double u = f.along/scale, v = f.across/scale;
            const double diamond = std::abs(fraction(u*1.7+phase)-.5)+std::abs(fraction(v*1.7+phase)-.5);
            const double band = edge < .035 ? .88 : edge < .075 ? .16 : edge < .10 ? .92 :
                diamond < .23 ? .85 : diamond < .34 ? .30 : diamond < .46 ? .65 : 0;
            paint.cover({237,213,165},band*texture.strength);
            paint.value *= 1+.40*grit(u*120,v*120,seed,120*size/scale);
            break;
        }
        case TextureKind::kilim: {
            const double u = local.x/scale, v = local.z/scale, s = size/scale;
            const double x = std::abs(uv.u-.5), y = std::abs(uv.v-.5), edge = .5-std::max(x,y);
            const double cross = std::floor(wave(u*2.2)*6)+std::floor(wave(v*1.7)*6);
            const double band = edge < .018 ? 1 : edge < .035 ? 0 : edge < .08 ? (cross >= 7 ? 0 : 1) :
                                edge < .09 ? 1 : cross == 5 || cross >= 9 ? .95 : cross == 4 ? .48 : 0;
            paint.cover({239,202,147},band);
            // Flat weave. Rows of weft with uneven, faded dye.
            paint.value *= 1+.34*grit(u*110,v*200,seed,160*s)+.16*contrast(350*s)*(wave(v*175)-.5)+.14*ripple(u*3,v*22,seed+1);
            break;
        }
        }
    }
    const double value = std::max(.02,paint.value);
    for (int i=0;i<3;++i) {
        // Shadows in wood and hide keep their red longer than their blue.
        const double tone = paint.warmth ? value*(1+paint.warmth*(value-1)*(i-1)) : value;
        look.albedo[i] = .026+.974*scene_light(std::clamp(paint.color[i]*tone,0.,250.),false); // nothing in a room is blacker
    }
    look.tilt = paint.tilt;
    look.gloss = std::clamp(paint.gloss,0.,1.);
    return look;
}
}
