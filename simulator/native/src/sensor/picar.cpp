#include "sensor/picar.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace sim {
namespace {
// Approximate response derived from indoor JPEGs at 640 x 480.
// These are model parameters, not measured hardware specifications.
// Widths are in output pixels. Noise is per pixel of a 640 pixel wide image.
constexpr float lens_blur = .6f, mosaic_blur = .6f, glare = .03f;
constexpr double exposure_target = .205; // mean linear signal, clipped at white
constexpr double lux_at_unit_gain = 88;  // longest exposure and highest gain
constexpr double electrons = 1200, gain_range = 1.4; // white level in the dark, and its growth in light
constexpr double read_noise = 1.8, black_level = .0035;
struct ByLight { double bright, dim; double at(double use) const { return bright+(dim-bright)*use; } };
// Denoising leaves a little grain, soft blotches of the full noise, and
// errors in colour that are several times larger.
constexpr float fine_grain = .3f, blotch_blur = .85f;
constexpr ByLight red_noise{3,2.5}, blue_noise{4,5.5};
constexpr ByLight luma_threshold{3,5}, luma_floor{.45,.25}, chroma_blur{2,2.7};
constexpr float sharpening = 1.6f, sharpening_limit = 30;

using Plane = std::vector<float>;

// The ISP's contrast curve, as straight lines between knots in 1/64 steps.
constexpr int knots = 33;
constexpr std::array<float,knots> signal_at{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,18,20,22,24,26,28,30,32,36,40,44,48,52,56,60,64};
constexpr std::array<float,knots> code_at{0,19.6f,36.3f,48.1f,59.6f,70.2f,80.9f,90.2f,100.2f,108.7f,116.9f,124.5f,
    132.2f,139.4f,146.3f,152.4f,158.1f,168.8f,178,185.8f,193.1f,199.4f,205.1f,209.3f,213.5f,221.8f,228.2f,233.3f,
    238.1f,242.6f,246.8f,250.9f,255};

struct Tone {
    static constexpr int steps = 1024;
    std::array<float,steps+2> code;  // by linear signal in 0..1
    std::array<float,256> signal, slope; // by code
    Tone() {
        for (int i=0,k=0;i<steps+2;++i) {
            const float x = std::min(64.f,i*64.f/steps);
            while (k+2 < knots && x > signal_at[k+1]) ++k;
            code[i] = code_at[k]+(x-signal_at[k])*(code_at[k+1]-code_at[k])/(signal_at[k+1]-signal_at[k]);
        }
        for (int i=0,k=0;i<256;++i) {
            while (k+2 < knots && i > code_at[k+1]) ++k;
            const float rise = (code_at[k+1]-code_at[k])/(signal_at[k+1]-signal_at[k]);
            signal[i] = (signal_at[k]+(i-code_at[k])/rise)/64;
            slope[i] = i < 254 ? rise*64 : 0; // clipped light carries no noise
        }
    }
};

// Quantiles of the normal distribution, looked up with 12 random bits.
std::array<float,4096> normal_table() {
    std::array<float,4096> table{};
    for (int i=0;i<2048;++i) {
        const double tail = (i+.5)/4096;
        double low = -6, high = 0;
        for (int j=0;j<40;++j) {
            const double x = (low+high)/2;
            (.5*std::erfc(-x/std::sqrt(2.)) < tail ? low : high) = x;
        }
        table[i] = float(low);
        table[4095-i] = float(-low);
    }
    return table;
}

uint64_t scramble(uint64_t z) {
    z = (z^(z>>30))*0xbf58476d1ce4e5b9ULL;
    z = (z^(z>>27))*0x94d049bb133111ebULL;
    return z^(z>>31);
}

// Separable Gaussian with the edge pixel repeated outside the image.
void blur(Plane& plane, int width, int height, double sigma) {
    if (sigma < .25) return;
    const int reach = std::max(1,int(2.6*sigma+.5));
    std::vector<float> weight(reach+1);
    float total = 0;
    for (int i=0;i<=reach;++i) {
        weight[i] = float(std::exp(-i*i/(2*sigma*sigma)));
        total += i ? 2*weight[i] : weight[i];
    }
    for (float& w : weight) w /= total;
    std::vector<float> line(width+2*reach);
    Plane rows(plane.size());
    for (int y=0;y<height;++y) {
        const float* in = plane.data()+size_t(y)*width;
        float* out = rows.data()+size_t(y)*width;
        std::fill_n(line.begin(),reach,in[0]);
        std::copy_n(in,width,line.begin()+reach);
        std::fill_n(line.end()-reach,reach,in[width-1]);
        const float* centre = line.data()+reach;
        for (int x=0;x<width;++x) out[x] = weight[0]*centre[x];
        for (int i=1;i<=reach;++i) {
            const float w = weight[i], *left = centre-i, *right = centre+i;
            for (int x=0;x<width;++x) out[x] += w*(left[x]+right[x]);
        }
    }
    for (int y=0;y<height;++y) {
        float* out = plane.data()+size_t(y)*width;
        const float* in = rows.data()+size_t(y)*width;
        for (int x=0;x<width;++x) out[x] = weight[0]*in[x];
        for (int i=1;i<=reach;++i) {
            const float w = weight[i];
            const float* above = rows.data()+size_t(std::max(0,y-i))*width;
            const float* below = rows.data()+size_t(std::min(height-1,y+i))*width;
            for (int x=0;x<width;++x) out[x] += w*(above[x]+below[x]);
        }
    }
}

// Block averages of an image, read back with linear interpolation. Serves
// the meter, the wide glare and both smooth shading terms.
class Coarse {
public:
    Coarse(int width, int height, int cell)
        : width(width), height(height), cell(cell), columns((width-1)/cell+1), rows((height-1)/cell+1),
          at_(width), part_(width), line_(columns+1) {
        for (int x=0;x<width;++x) locate(x,columns,at_[x],part_[x]);
    }

    Plane reduce(const Plane& full) const {
        Plane result(size_t(columns)*rows);
        for (int y=0;y<height;++y) {
            const float* in = full.data()+size_t(y)*width;
            float* out = result.data()+size_t(y/cell)*columns;
            const int whole = width/cell;
            for (int i=0;i<whole;++i) {
                float sum = 0;
                for (int x=0;x<cell;++x) sum += in[i*cell+x];
                out[i] += sum;
            }
            for (int x=whole*cell;x<width;++x) out[whole] += in[x];
        }
        for (int j=0;j<rows;++j) for (int i=0;i<columns;++i)
            result[size_t(j)*columns+i] /= float(std::min(cell,width-i*cell)*std::min(cell,height-j*cell));
        return result;
    }

    void row(const Plane& plane, int y, float* out) const {
        int j;
        float part;
        locate(y,rows,j,part);
        const float* a = plane.data()+size_t(j)*columns;
        const float* b = j+1 < rows ? a+columns : a;
        for (int i=0;i<columns;++i) line_[i] = a[i]+part*(b[i]-a[i]);
        line_[columns] = line_[columns-1];
        for (int x=0;x<width;++x) {
            const float *v = line_.data()+at_[x];
            out[x] = v[0]+part_[x]*(v[1]-v[0]);
        }
    }

    const int width, height, cell, columns, rows;
private:
    void locate(int pixel, int count, int& at, float& part) const {
        const float position = std::clamp((pixel+.5f)/cell-.5f,0.f,float(count-1));
        at = int(position);
        part = position-at;
    }
    std::vector<int> at_;
    std::vector<float> part_;
    mutable std::vector<float> line_; // one row, local to this exposure
};

// Weigh the middle of the picture and stop counting light above white, so a
// window cannot pull the whole room down.
double meter(const Coarse& grid, const std::array<Plane,3>& light) {
    std::vector<double> luma(light[0].size()), weight(luma.size());
    double total = 0;
    for (int y=0;y<grid.rows;++y) for (int x=0;x<grid.columns;++x) {
        const size_t i = size_t(y)*grid.columns+x;
        const double u = (2*x+1.)/grid.columns-1, v = (2*y+1.)/grid.rows-1;
        luma[i] = .2126*light[0][i]+.7152*light[1][i]+.0722*light[2][i];
        total += weight[i] = 1/(1+.9*(u*u+v*v));
    }
    double low = 0, high = 64;
    for (int i=0;i<24;++i) {
        const double gain = (low+high)/2;
        double sum = 0;
        for (size_t j=0;j<luma.size();++j) sum += weight[j]*std::min(1.,gain*luma[j]);
        (sum < exposure_target*total ? low : high) = gain;
    }
    return (low+high)/2;
}
}

std::vector<unsigned char> develop_picar(const LinearRgbImage& light, const Exposure& exposure) {
    static const Tone tone;
    static const auto normal = normal_table();
    const auto [width,height] = light.size;
    const size_t count = size_t(width)*height;
    if (width < 1 || height < 1 || light.channels.size() != 3*count || !(exposure.lux > 0))
        throw std::invalid_argument("Invalid camera exposure");
    const double scale = width/640.;

    std::array<Plane,3> image;
    for (int c=0;c<3;++c) {
        image[c].resize(count);
        for (size_t i=0;i<count;++i) image[c][i] = float(light.channels[3*i+c]);
    }
    const Coarse grid(width,height,8);
    std::array<Plane,3> halo;
    for (int c=0;c<3;++c) halo[c] = grid.reduce(image[c]);

    // Expose for the scene, up to the longest exposure and highest gain.
    const double most = exposure.lux/lux_at_unit_gain, gain = std::min(meter(grid,halo),most), use = gain/most;
    const double white = electrons*std::min(gain_range,1/use)/(scale*scale);
    const double read = read_noise/white;
    const float red_error = float(red_noise.at(use)), blue_error = float(blue_noise.at(use));

    for (auto& plane : halo) {
        auto wide = plane;
        blur(plane,grid.columns,grid.rows,1.6*scale);
        blur(wide,grid.columns,grid.rows,8*scale);
        for (size_t i=0;i<plane.size();++i) plane[i] = .55f*plane[i]+.45f*wide[i];
    }
    // The wide lens leaves the edges yellow and the lower middle blue.
    Plane falloff(halo[0].size()), tint(falloff.size());
    for (int y=0;y<grid.rows;++y) for (int x=0;x<grid.columns;++x) {
        const size_t i = size_t(y)*grid.columns+x;
        const double u = std::min(1.,(x+.5)*grid.cell/width)*2-1, v = std::min(1.,(y+.5)*grid.cell/height)*2-1;
        const double t = std::clamp((u*u+v*v-.18)/.82,0.,1.);
        falloff[i] = float(gain*(1-exposure.vignette*t*t*(3-2*t)));
        tint[i] = float(std::exp(.30*v-.10*u*u+.12*v*v-.28*u*u*v));
    }

    // Signal and noise per pixel, then the contrast curve. Keep luma and two
    // colour differences in display codes, as the camera's own cleanup does.
    for (auto& plane : image) blur(plane,width,height,lens_blur);
    Plane luma(count), cb(count), cr(count), blotch(count);
    Plane veil(width), dim(width), blue(width);
    std::array<Plane,3> signal{veil,veil,veil}, grain = signal;
    const float shot = float(1/white), floor = float(read*read);
    const uint64_t seed = scramble(exposure.seed+0x9e3779b97f4a7c15ULL);
    for (int y=0;y<height;++y) {
        const size_t row = size_t(y)*width;
        grid.row(falloff,y,dim.data());
        grid.row(tint,y,blue.data());
        for (int c=0;c<3;++c) {
            grid.row(halo[c],y,veil.data());
            const float* in = image[c].data()+row;
            float* out = signal[c].data();
            for (int x=0;x<width;++x) out[x] = dim[x]*((1-glare)*in[x]+glare*veil[x]);
        }
        for (int x=0;x<width;++x) signal[2][x] *= blue[x];
        // One step at a time over the row lets the compiler use its vectors.
        for (int c=0;c<3;++c)
            for (int x=0;x<width;++x) grain[c][x] = std::sqrt(signal[c][x]*shot+floor);
        // One luma error and two colour errors that leave luma alone.
        for (int x=0;x<width;++x) {
            const uint64_t bits = scramble(seed+(row+x)*0x9e3779b97f4a7c15ULL);
            const float l = fine_grain*normal[bits&4095], r = red_error*normal[(bits>>12)&4095];
            const float b = blue_error*normal[(bits>>24)&4095];
            blotch[row+x] = grain[1][x]*normal[(bits>>36)&4095];
            grain[0][x] *= l+r;
            grain[1][x] *= l-.509f*r-.194f*b;
            grain[2][x] *= l+b;
        }
        for (int c=0;c<3;++c) {
            const float* error = grain[c].data();
            float* value = signal[c].data();
            for (int x=0;x<width;++x)
                value[x] = std::min(1.f,std::max(0.f,value[x]-float(black_level)+error[x]))*Tone::steps;
            for (int x=0;x<width;++x) {
                const int i = int(value[x]);
                value[x] = tone.code[i]+(value[x]-float(i))*(tone.code[i+1]-tone.code[i]);
            }
        }
        const float *red = signal[0].data(), *green = signal[1].data(), *violet = signal[2].data();
        float *bright = luma.data()+row, *u = cb.data()+row, *v = cr.data()+row;
        for (int x=0;x<width;++x) {
            const float brightness = .299f*red[x]+.587f*green[x]+.114f*violet[x];
            bright[x] = brightness;
            blotch[row+x] *= tone.slope[int(std::min(255.f,brightness))];
            u[x] = .564f*(violet[x]-brightness);
            v[x] = .713f*(red[x]-brightness);
        }
    }

    // Keep luma detail only where it stands out from the noise expected at
    // that level, and sharpen what is kept. This leaves flat walls blotchy
    // and preserves fine carpet detail.
    std::array<float,256> expected;
    for (int i=0;i<256;++i)
        expected[i] = float(tone.slope[i]*tone.slope[i]*(tone.signal[i]/white+read*read));
    blur(luma,width,height,mosaic_blur);
    Plane base = luma, energy(count);
    blur(base,width,height,1.05);
    for (size_t i=0;i<count;++i) energy[i] = (luma[i]-base[i])*(luma[i]-base[i]);
    blur(energy,width,height,1.2);
    blur(blotch,width,height,blotch_blur*scale);
    const float threshold = float(.3*fine_grain*fine_grain*luma_threshold.at(use)), least = float(luma_floor.at(use));
    for (size_t i=0;i<count;++i) {
        const float limit = threshold*expected[int(std::clamp(base[i],0.f,255.f))], square = energy[i]*energy[i];
        const float keep = least+(1-least)*square/(square+limit*limit+1e-9f);
        const float detail = keep*(luma[i]-base[i]);
        luma[i] = base[i]+blotch[i]+detail+std::clamp(sharpening*detail,-sharpening_limit,sharpening_limit);
    }

    // Colour is cleaned at half resolution, where JPEG also stores it.
    const Coarse half(width,height,2);
    const auto level = half.reduce(base);
    auto clean = [&](const Plane& plane, double share) {
        const auto fine = half.reduce(plane);
        auto result = fine;
        blur(result,half.columns,half.rows,chroma_blur.at(use)*scale/2);
        const float factor = float(share);
        for (size_t i=0;i<fine.size();++i) {
            const float gap = fine[i]-result[i], square = gap*gap;
            const float limit = factor*expected[int(std::clamp(level[i],0.f,255.f))];
            result[i] += gap*square/(square+limit+1e-9f);
        }
        return result;
    };
    const auto blueness = clean(cb,.25*blue_error*blue_error), redness = clean(cr,.4*red_error*red_error);
    std::vector<unsigned char> rgb(3*count);
    Plane b(width), r(width);
    auto pack = [](float code) {
        const int value = int(code+.5f);
        return static_cast<unsigned char>(value < 0 ? 0 : value > 255 ? 255 : value);
    };
    for (int y=0;y<height;++y) {
        half.row(blueness,y,b.data());
        half.row(redness,y,r.data());
        const float* in = luma.data()+size_t(y)*width;
        auto* out = rgb.data()+3*size_t(y)*width;
        for (int x=0;x<width;++x) {
            out[3*x] = pack(in[x]+1.402f*r[x]);
            out[3*x+1] = pack(in[x]-.344f*b[x]-.714f*r[x]);
            out[3*x+2] = pack(in[x]+1.772f*b[x]);
        }
    }
    return rgb;
}
}
