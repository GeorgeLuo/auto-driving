#include "lab/overview.hpp"
#include "lab/lettering.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string_view>
#include <utility>

namespace sim::lab {
namespace {
using namespace tones;
constexpr Tone ink{10,10,10}, panel{21,21,21};
constexpr int margin = 24, gap = 16, thumb_width = overview_picture.width, thumb_height = overview_picture.height;
constexpr int body = 12, title = 16, line = 17, heading = 32, page_height = 2400;
using Lines = std::vector<std::string>;

class Lettering {
public:
    const Letter& letter(char c, int size) {
        auto [entry,added] = letters_.try_emplace({c,size});
        if (added) entry->second = draw_letter(c,size);
        return entry->second;
    }

    int measure(std::string_view text, int size) {
        int width = 0;
        for (char c : text) width += letter(c,size).advance;
        return width;
    }

    // Break between words, and inside a word only if it is too long for a line.
    // Cut off what would take more than the given number of lines.
    Lines wrap(std::string_view text, int width, std::size_t most) {
        Lines lines;
        int used = 0;
        for (std::size_t at=0;at<text.size() && lines.size()<=most;) {
            const auto end = std::min(text.find(' ',at),text.size());
            const auto word = text.substr(at,end-at);
            at = end+1;
            const int space = letter(' ',body).advance, length = measure(word,body);
            if (!lines.empty() && used+space+length <= width) {
                lines.back().append(" ").append(word);
                used += space+length;
                continue;
            }
            lines.emplace_back();
            used = 0;
            for (char c : word) {
                const int advance = letter(c,body).advance;
                if (used && used+advance > width) {
                    if (lines.size() > most) break;
                    lines.emplace_back();
                    used = 0;
                }
                lines.back() += c;
                used += advance;
            }
        }
        if (lines.size() > most) {
            lines.resize(most);
            auto& last = lines.back();
            last.resize(last.size()-std::min<std::size_t>(last.size(),3));
            last += "...";
        }
        return lines;
    }

private:
    std::map<std::pair<char,int>,Letter> letters_;
};

class Page {
public:
    Page(int width, Lettering& lettering)
        : image_{{width,page_height},std::vector<unsigned char>(std::size_t(width)*page_height*3)}, lettering_(lettering) {
        fill(0,0,width,page_height,ink);
    }

    void fill(int x, int y, int w, int h, Tone color) {
        for (int v=y;v<y+h;++v) for (int u=x;u<x+w;++u) blend(u,v,color,255);
    }

    int text(int x, int y, std::string_view text, int size, Tone color) {
        for (char c : text) {
            const auto& mask = lettering_.letter(c,size);
            for (int v=0;v<mask.height;++v)
                for (int u=0;u<mask.width;++u) blend(x-2+u,y-2+v,color,mask.coverage[v*mask.width+u]);
            x += mask.advance;
        }
        return x;
    }

    // Each pixel averages the part of the source that it covers.
    void picture(int x, int y, const DecodedImage& source) {
        const auto [columns,rows] = source.size;
        const double scale = std::max(double(columns)/thumb_width,double(rows)/thumb_height);
        const int w = std::max(1,int(std::round(columns/scale))), h = std::max(1,int(std::round(rows/scale)));
        x += (thumb_width-w)/2;
        y += (thumb_height-h)/2;
        for (int v=0;v<h;++v)
            for (int u=0;u<w;++u) {
                const double top = double(v)*rows/h, bottom = double(v+1)*rows/h;
                const double left = double(u)*columns/w, right = double(u+1)*columns/w;
                std::array<double,3> sum{};
                for (int b=int(top);b<std::min(double(rows),bottom);++b)
                    for (int a=int(left);a<std::min(double(columns),right);++a) {
                        const double share = (std::min(bottom,b+1.)-std::max(top,double(b)))*
                                             (std::min(right,a+1.)-std::max(left,double(a)));
                        for (int c=0;c<3;++c) sum[c] += share*source.rgb[3*(std::size_t(b)*columns+a)+c];
                    }
                auto level = [&](int c) { return int(std::lround(sum[c]/((bottom-top)*(right-left)))); };
                blend(x+u,y+v,{level(0),level(1),level(2)},255);
            }
    }

    DecodedImage finish(int height) {
        image_.size.height = height;
        image_.rgb.resize(std::size_t(image_.size.width)*height*3);
        return std::move(image_);
    }

private:
    DecodedImage image_;
    Lettering& lettering_;

    void blend(int x, int y, Tone color, int alpha) {
        if (!alpha || x < 0 || y < 0 || x >= image_.size.width || y >= image_.size.height) return;
        auto* pixel = &image_.rgb[3*(std::size_t(y)*image_.size.width+x)];
        const int channels[] = {color.r,color.g,color.b};
        for (int c=0;c<3;++c) pixel[c] = static_cast<unsigned char>(pixel[c]+(channels[c]-pixel[c])*alpha/255);
    }
};

class Sheet {
public:
    Sheet(int width, const Overview& overview, const OverviewPage& page)
        : width_(width), overview_(overview), sink_(page) {}

    void add(const OverviewSection& section) {
        const auto columns = std::size_t(section.columns);
        const auto notes = paragraphs(section.notes,width_-2*margin,4);
        const int above = section.title.empty() ? 0 : heading+line*count(notes)+(notes.empty() ? 0 : gap/2);
        for (std::size_t first=0;first==0 || first<section.tiles.size();first+=columns) {
            const auto row = prepare(section,first,std::min(first+columns,section.tiles.size()));
            const bool fresh = reserve((first ? heading : above)+row.height);
            if (!section.title.empty() && (fresh || !first)) {
                const int end = page_->text(margin,y_,section.title,title,light);
                page_->text(end+gap,y_+4,first ? "continued" : section.summary,body,grey);
                if (!first) write(notes,margin,y_+heading);
                y_ += first ? heading : above;
            }
            for (std::size_t i=0;i<row.tiles.size();++i) draw(row.tiles[i],margin+int(i)*(thumb_width+gap));
            y_ += row.height;
        }
    }

    void finish() {
        if (page_) sink_(page_->finish(y_+margin-gap));
        page_.reset();
    }

private:
    struct Note { Tone tone; Lines lines; };
    struct Tile {
        const OverviewTile* source;
        Lines label, caption;
        std::vector<Note> notes;
        int below = 0;
    };
    struct Row { std::vector<Tile> tiles; int height = 0; };

    int width_, y_ = 0;
    const Overview& overview_;
    const OverviewPage& sink_;
    Lettering lettering_;
    std::unique_ptr<Page> page_;

    std::vector<Note> paragraphs(const std::vector<OverviewNote>& notes, int width, std::size_t most) {
        std::vector<Note> result;
        for (const auto& note : notes) result.push_back({note.tone,lettering_.wrap(note.label+" "+note.text,width,most)});
        return result;
    }

    static int count(const std::vector<Note>& notes) {
        std::size_t lines = 0;
        for (const auto& note : notes) lines += note.lines.size();
        return int(lines);
    }

    Row prepare(const OverviewSection& section, std::size_t first, std::size_t last) {
        Row row;
        int align = 0;
        for (auto i=first;i<last;++i) {
            const auto& tile = section.tiles[i];
            const bool blank = !tile.picture;
            row.tiles.push_back({&tile,lettering_.wrap(tile.title,thumb_width,8),lettering_.wrap(tile.caption,thumb_width,8),
                                 paragraphs(tile.notes,blank ? thumb_width-2*gap : thumb_width,12)});
            auto& ready = row.tiles.back();
            ready.below = int(ready.label.size()+ready.caption.size())+!tile.mark.empty();
            if (!blank && !ready.notes.empty()) align = std::max(align,ready.below);
        }
        for (auto& tile : row.tiles) {
            const int lines = count(tile.notes);
            const bool picture = bool(tile.source->picture);
            if (picture && lines) tile.below = align;
            const int height = picture ? thumb_height+line*lines : std::max(thumb_height,2*gap+line*lines);
            row.height = std::max(row.height,height+8+line*tile.below);
        }
        row.height += gap;
        return row;
    }

    // Start another page if the next block would not fit on this one.
    bool reserve(int height) {
        if (page_ && y_+height <= page_height-margin) return false;
        finish();
        page_ = std::make_unique<Page>(width_,lettering_);
        page_->text(margin,margin,overview_.title,title,light);
        y_ = write(lettering_.wrap(overview_.subtitle,width_-2*margin,4),margin,margin+25,grey);
        if (!overview_.legend.empty()) y_ += gap/2;
        y_ = write(paragraphs(overview_.legend,width_-2*margin,2),margin,y_)+gap;
        return true;
    }

    int write(const Lines& lines, int x, int y, Tone color) {
        for (const auto& text : lines) {
            page_->text(x,y,text,body,color);
            y += line;
        }
        return y;
    }

    // Only the first word carries the colour.
    int write(const std::vector<Note>& notes, int x, int y) {
        for (const auto& note : notes) {
            const auto& first = note.lines.front();
            const auto word = std::min(first.find(' '),first.size());
            const int end = page_->text(x,y,first.substr(0,word),body,note.tone);
            page_->text(end,y,first.substr(word),body,grey);
            y = write(Lines(note.lines.begin()+1,note.lines.end()),x,y+line,grey);
        }
        return y;
    }

    void draw(const Tile& tile, int x) {
        int y = y_+thumb_height+8;
        if (!tile.source->picture) {
            const int height = std::max(thumb_height,2*gap+line*count(tile.notes));
            page_->fill(x,y_,thumb_width,height,panel);
            write(tile.notes,x+gap,y_+gap);
            y = y_+height+8;
        } else {
            page_->fill(x,y_,thumb_width,thumb_height,panel);
            page_->picture(x,y_,tile.source->picture());
        }
        y = write(tile.label,x,y,light);
        y = write(tile.caption,x,y,grey);
        if (!tile.source->mark.empty()) y = write(Lines{tile.source->mark},x,y,gold);
        if (tile.source->picture) write(tile.notes,x,y_+thumb_height+8+tile.below*line);
    }
};
}

void draw_overview(const Overview& overview, const OverviewPage& page) {
    std::size_t widest = 3; // room for the headings
    for (const auto& section : overview.sections)
        widest = std::max(widest,std::min(section.tiles.size(),std::size_t(section.columns)));
    Sheet sheet(2*margin+int(widest)*(thumb_width+gap)-gap,overview,page);
    for (const auto& section : overview.sections) sheet.add(section);
    sheet.finish();
}
}
