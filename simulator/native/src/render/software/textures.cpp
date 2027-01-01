#include "render/software/textures.hpp"
#include "core/noise.hpp"

namespace sim::software {
namespace {
double fraction(double x) { return x-std::floor(x); }
double wave(double x) { return 1-std::abs(2*fraction(x)-1); }
double mix(double a, double b, double t) { return a+(b-a)*t; }
double smooth(double t) { return t*t*(3-2*t); }

uint32_t cell_noise(double x, double y, uint32_t seed) {
    auto i = static_cast<uint32_t>(static_cast<int64_t>(std::floor(x)));
    auto j = static_cast<uint32_t>(static_cast<int64_t>(std::floor(y)));
    return noise(i,j,seed)&255;
}

double random_cell(double x, double y, uint32_t seed) {
    return cell_noise(x,y,seed)/255.0;
}

double mottling(double x, double y, uint32_t seed) {
    double u = smooth(fraction(x)), v = smooth(fraction(y));
    return mix(mix(random_cell(x,y,seed),random_cell(x+1,y,seed),u),
               mix(random_cell(x,y+1,seed),random_cell(x+1,y+1,seed),u),v);
}

// What is left of a pattern after averaging it over a pixel that spans the
// given number of its cells. A rational fit of exp(-.32 x^2), zero past 3.
double contrast(double cells) {
    if (cells >= 3) return 0;
    const double q = cells*cells, t = 1-q/9;
    return t*t/(1+.1*q);
}

// Blend the four cell values around a point, centred on zero.
double ripple(double x, double y, uint32_t seed) {
    int64_t i = int64_t(x), j = int64_t(y);
    i -= x < double(i);
    j -= y < double(j);
    const double u = smooth(x-double(i)), v = smooth(y-double(j));
    auto cell = [&](int64_t a, int64_t b) { return double(noise(uint32_t(a),uint32_t(b),seed)&255); };
    const double top = mix(cell(i,j),cell(i+1,j),u), bottom = mix(cell(i,j+1),cell(i+1,j+1),u);
    return mix(top,bottom,v)/255-.5;
}

// Random cells. A photographic pixel never resolves their square outline. Up
// close, finer octaves keep the same overall contrast down to the pixel size.
template<bool Area>
double grit(double x, double y, uint32_t seed, double cells) {
    if constexpr (!Area) return random_cell(x,y,seed);
    constexpr double amplitudes[] = {.5,.75,1,1.1};
    double value = .5;
    for (int octave=0;octave<4 && cells<3;++octave) {
        value += amplitudes[octave]*contrast(cells)*ripple(x,y,seed+1013*octave);
        x = 2.2*x+.37;
        y = 2.2*y+.71;
        cells *= 2.2;
    }
    return value;
}

template<bool Area>
double figure(double x, double y, uint32_t seed, double cells) {
    if constexpr (!Area) return mottling(x,y,seed);
    const double share = contrast(cells);
    return share > 0 ? .5+share*ripple(x,y,seed) : .5;
}

// A dark line where joint falls to zero. Averaged over a pixel wider than
// the line it spreads and fades by the same factor.
template<bool Area>
double seam(double joint, double floor, double rise, double lines) {
    if constexpr (!Area) return floor+rise*smooth(std::min(1.,joint*24));
    return 1-rise/(1+lines)*(1-smooth(std::min(1.,joint*24/(1+lines))));
}

double cardboard_ink(UV uv, uint32_t seed) {
    if (uv.u < .17 || uv.u > .82 || uv.v < .23 || uv.v > .66) return 0;
    if (uv.v < .29) return .65;
    if (uv.u < .43 && uv.v < .45) return fraction(uv.v*44) < .28 ? .58 : 0;
    if (uv.u > .52 && uv.v > .40 && uv.v < .61)
        return random_cell(uv.u*110,0,seed) > .34 ? .86 : 0;
    return 0;
}

int texel_index(double coordinate, int size, TextureWrap wrap) {
    switch (wrap) {
    case TextureWrap::repeat: coordinate = fraction(coordinate); break;
    case TextureWrap::clamp: coordinate = std::clamp(coordinate,0.,1.); break;
    case TextureWrap::mirror: coordinate = wave(coordinate*.5); break;
    }
    return std::min(static_cast<int>(coordinate*size),size-1);
}

std::array<double,3> sample_image(const Texture& texture, UV uv, bool area) {
    const auto& image = *texture.image;
    if (area) {
        // Blend the four nearest texels, as a lens never sees their corners.
        const double u = uv.u/texture.scale*image.width-.5, v = uv.v/texture.scale*image.height-.5;
        std::array<double,3> color{};
        for (int j=0;j<2;++j) for (int i=0;i<2;++i) {
            const double weight = (i ? fraction(u) : 1-fraction(u))*(j ? fraction(v) : 1-fraction(v));
            const int x = texel_index((std::floor(u)+i+.5)/image.width,image.width,texture.wrap_u);
            const int y = texel_index((std::floor(v)+j+.5)/image.height,image.height,texture.wrap_v);
            for (int c=0;c<3;++c) color[c] += weight*image.rgb[(size_t(y)*image.width+x)*3+c];
        }
        return color;
    }
    int x = texel_index(uv.u/texture.scale,image.width,texture.wrap_u);
    int y = texel_index(uv.v/texture.scale,image.height,texture.wrap_v);
    size_t index = (size_t(y)*image.width+x)*3;
    return {double(image.rgb[index]),double(image.rgb[index+1]),double(image.rgb[index+2])};
}

template<bool Area>
std::array<double,3> sample(const Material& material, const std::array<int,3>& base,
                            const Surface& surface, Vec3 view_ray, double brightness, double footprint) {
    const auto& texture = material.texture;
    std::array<double,3> color{double(base[0]),double(base[1]),double(base[2])};
    if (texture.kind == TextureKind::none)
        return {base[0]*brightness,base[1]*brightness,base[2]*brightness};

    const double size = footprint/texture.scale;
    if (texture.kind == TextureKind::grain) {
        auto grain = surface.grain_uv;
        if constexpr (Area) {
            brightness *= .92+.16*grit<Area>(grain.u*80/texture.scale,grain.v*80/texture.scale,texture.seed,80*size);
        } else {
            auto value = cell_noise(grain.u*80/texture.scale,grain.v*80/texture.scale,texture.seed);
            // Preserve the old operation order before the camera truncates to bytes.
            brightness *= .92 + .16*value/255.0;
        }
        return {base[0]*brightness,base[1]*brightness,base[2]*brightness};
    }
    if (texture.kind == TextureKind::image) {
        const auto texel = sample_image(texture,surface.uv,Area);
        for (size_t i=0;i<3;++i) color[i] *= texel[i]/255;
    } else {
        double u = surface.surface_uv.u/texture.scale, v = surface.surface_uv.v/texture.scale;
        double phase = random_cell(0,0,texture.seed);
        double variation = 1;
        switch (texture.kind) {
        case TextureKind::oak: {
            // Rift-sawn planks. Offset the end joints, tone and grain drift
            // independently on each board so the seams stay fixed in the room.
            double row = u*5.6;
            double cut = v*.61+random_cell(row,0,texture.seed);
            auto seed = texture.seed+cell_noise(row,cut,texture.seed+1);
            double bend = mottling(u*10,v*2.8,seed);
            double grain = figure<Area>(u*190+9*bend,v*5,seed+1,31*size);
            double ring = wave(52*u+3*bend+.25*grain);
            double joint = std::min(wave(row),9*wave(cut));
            variation = .66+.23*random_cell(row,cut,texture.seed+2)+.16*grain+.12*bend+.11*ring;
            variation *= seam<Area>(joint,.42,.58,269*size);
            variation += .072*(grit<Area>(380*u+bend,75*v,seed+3,169*size)-.5);
            break;
        }
        case TextureKind::plaster:
            variation = .89+.12*mottling(u*2,v*2,texture.seed)+.10*grit<Area>(u*210,v*210,texture.seed+1,210*size);
            break;
        case TextureKind::brick: {
            double course = v*12.5;
            double brick = u*4.25+.5*std::floor(course);
            double joint = std::min(wave(course),3*wave(brick));
            double speck = grit<Area>(u*125,v*125,texture.seed+2,125*size);
            // Spread a mortar line thinner than the pixel, and fade it to match.
            const double spread = Area ? 1+125*size : 1;
            double face = smooth(std::clamp((joint/spread+.08*speck-.09)*9,0.,1.));
            if constexpr (Area) face = 1-(.13+contrast(25*size)*(1-face-.13*spread)/spread);
            for (double& channel : color) channel = mix(170.,channel,face);
            variation = .62+.26*random_cell(brick,course,texture.seed)+.17*speck+
                        .25*figure<Area>(u*24,v*24,texture.seed+1,24*size);
            break;
        }
        case TextureKind::kilim: {
            double x = std::abs(surface.uv.u-.5), y = std::abs(surface.uv.v-.5);
            double edge = .5-std::max(x,y);
            double cross = std::floor(wave(u*2.2)*6)+std::floor(wave(v*1.7)*6);
            double band = edge < .018 ? 1 : edge < .035 ? 0 : edge < .08 ? (cross >= 7 ? 0 : 1) :
                          edge < .09 ? 1 : cross == 5 || cross >= 9 ? .95 : cross == 4 ? .48 : 0;
            constexpr std::array<double,3> yarn{239,202,147};
            for (int i=0;i<3;++i) color[i] = mix(color[i],yarn[i],band);
            variation = .77+.31*grit<Area>(u*235,v*235,texture.seed,235*size)+
                        .13*(Area ? .5+contrast(350*size)*(wave(v*175)-.5) : wave(v*175));
            break;
        }
        case TextureKind::carpet:
            variation = .67+.40*mottling(u*3.5,v*3.5,texture.seed);
            if constexpr (Area) {
                // Tufts catch the light and the gaps between them fall into
                // shadow, so the dark side of the pattern is the deeper one.
                const double pile = grit<Area>(u*145,v*145,texture.seed+1,145*size)-.5;
                variation += .14+pile*(pile < 0 ? .74 : .48);
            } else variation += .25*random_cell(u*145,v*145,texture.seed+1);
            break;
        case TextureKind::cardboard: {
            variation = .87+.14*(Area ? .5+contrast(126*size)*(wave(u*63+phase)-.5) : wave(u*63+phase))+
                        .09*grit<Area>(u*165,v*110,texture.seed,135*size);
            double decal = texture.print && !surface.top ? cardboard_ink(surface.uv,texture.seed) : 0;
            for (double& channel : color) channel = mix(channel,27.,decal*texture.strength);
            if (texture.tape && std::abs(surface.uv.u-.46-.08*phase) < .075) {
                constexpr std::array<double,3> tape{213,174,105};
                for (size_t i=0;i<3;++i) color[i] = mix(color[i],tape[i],.9*texture.strength);
                variation = .94+.10*std::abs(dot(surface.normal,unit(view_ray)));
            }
            break;
        }
        case TextureKind::leather: {
            double bend = mottling(u*5,v*5,texture.seed);
            double crease = std::max(0.,wave(v*23+.9*bend)-.82)*3.5;
            double grazing = 1-std::abs(dot(surface.normal,unit(view_ray)));
            double sheen = .35*grazing*grazing;
            variation = .93-.30*crease+.13*grit<Area>(u*120,v*120,texture.seed,120*size)+sheen;
            break;
        }
        case TextureKind::floorboards: {
            // Stagger the ends by row. Change tone and grain at board joints,
            // keeping the pattern fixed in world coordinates across frames.
            double row = u*6+.5;
            double board = v+random_cell(row,0,texture.seed);
            auto seed = texture.seed+cell_noise(row,board,texture.seed+1);
            double bend = mottling(u*9,v*2,seed);
            double grain = figure<Area>(u*90+bend*4,v*5,seed+1,21*size);
            double joint = std::min(wave(row),6*wave(board));
            variation = .72+.23*random_cell(row,board,texture.seed+2)+.24*grain+.10*bend;
            variation *= seam<Area>(joint,.64,.36,288*size);
            break;
        }
        case TextureKind::wood: {
            double growth = wave(u*25+2.1*mottling(u*5,v*1.9,texture.seed)+phase);
            variation = .70+.33*growth+.16*figure<Area>(u*35,v*3,texture.seed+1,10*size);
            break;
        }
        case TextureKind::fabric: {
            double warp = u*104+phase, weft = v*110+phase;
            bool over = fraction((std::floor(warp)+std::floor(weft))*.5) == 0;
            const double yarn = wave(over ? warp : weft);
            variation = .76+.32*(Area ? .5+contrast(214*size)*(yarn-.5) : yarn)+
                        .13*grit<Area>(warp,weft,texture.seed,107*size);
            break;
        }
        case TextureKind::patterned_rug: {
            UV uv = surface.uv;
            double edge = std::min({uv.u,1-uv.u,uv.v,1-uv.v});
            double diamond = std::abs(fraction(u*1.7+phase)-.5)+std::abs(fraction(v*1.7+phase)-.5);
            double band = edge < .035 ? .88 : edge < .075 ? .16 : edge < .10 ? .92 :
                diamond < .23 ? .85 : diamond < .34 ? .30 : diamond < .46 ? .65 : 0;
            constexpr std::array<double,3> pattern{237,213,165};
            for (size_t i=0;i<3;++i) color[i] = mix(color[i],pattern[i],band*texture.strength);
            variation = .86+.25*grit<Area>(u*120,v*120,texture.seed,120*size);
            break;
        }
        default: break;
        }
        brightness *= mix(1,variation,texture.strength);
    }
    return {color[0]*brightness,color[1]*brightness,color[2]*brightness};
}
}

std::array<double,3> texture_color(const Material& material, const std::array<int,3>& base,
                                   const Surface& surface, Vec3 view_ray, double brightness, double footprint) {
    return footprint > 0 ? sample<true>(material,base,surface,view_ray,brightness,footprint)
                         : sample<false>(material,base,surface,view_ray,brightness,0);
}
}
