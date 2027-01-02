#include "lab/clearance.hpp"
#include "lab/comparison_report.hpp"
#include "lab/desktop/comparison_view.hpp"
#include <algorithm>
#include <cmath>
#include <set>

namespace sim::lab {
namespace {
using namespace palette;
using std::to_string;
constexpr std::array<const char*,5> speed_labels{"0.25x","0.5x","1x","2x","4x"};
constexpr std::array<const char*,5> filter_labels{"All","Contact differs","Commands differ","Same","Excluded"};

// The list of cases, and the selected one beside it.
constexpr Rect table{16,128,888,656}, summary{920,128,344,656};
constexpr int row_height = 34, first_row_y = 206, condition_room = 360;
// Two cameras over one clock. Nothing is ever drawn on a camera picture.
constexpr Rect pane_boxes[] = {{16,72,616,526},{648,72,616,526}};
constexpr Rect chart{344,660,908,84};
constexpr int clock_x = 272, clock_right = 1264, status_y = 610, event_y = 632, transport_y = 752;

Color faded(Color tone, int alpha) { tone.a = Uint8(alpha); return tone; }

std::string plural(std::size_t n, const char* one) { return to_string(n)+" "+one+(n == 1 ? "" : "s"); }

// A cell has no room for the reason behind an exclusion. The summary does.
std::string first_clause(const std::string& text) { return text.substr(0,text.find(". ")); }

std::string levels_text(const Levels& levels) {
    std::string text;
    for (const auto& [factor,level] : levels) text += (text.empty() ? "" : ", ")+factor+"="+level;
    return text.empty() ? "as supplied" : text;
}

// A button that also teaches its key.
void key_button(Canvas& c, Controls& controls, Rect box, std::string_view label, std::string_view key,
                SDL_Scancode action, bool selected = false) {
    controls.button(c,box,"",action,selected);
    c.text(box.x+12,box.y+(box.h-15)/2,label,13,light);
    c.right(box.x+box.w-12,box.y+(box.h-15)/2,key,13,grey);
}

// A policy that did not repeat leaves no result, but it is known where its
// drives part.
std::string outcome_text(const Series& series) {
    if (series.result()) return series_outcome(series);
    if (series.ending != Ending::different || !series.repeat) return "Excluded: "+series_outcome(series);
    const auto& at = series.repeat->differs_at;
    return at ? "Excluded: repeats differ from "+decimal_text(*at,2)+" s" : "Excluded: repeats differ in images or ending";
}

// Marks everything that only the evaluator knows.
void evaluator_frame(Canvas& c, Rect box) {
    c.outline(box,gold);
    // Keep the whole plan visible, especially contact points near a corner.
    c.text(box.x,box.y-20,"Evaluator",11,gold);
    c.right(box.x+box.w,box.y-20,"Initial layout",11,grey);
}
}

void ComparisonView::draw() {
    auto& c = canvas_;
    c.clear(ink);
    controls_.clear();
    if (page_ == Page::cases) draw_cases();
    else draw_drives();
    if (!feedback_.active()) {
        controls_.launcher(c);
        if (controls_.open) show_controls();
    }
    feedback_.button(c);
    if (feedback_.active())
        feedback_.draw(c,position_,saves_,[this](const auto& dir) { return feedback_context(dir); });
    c.present();
    dirty_ = false;
}

void ComparisonView::show_controls() {
    const auto play = playing_ ? "Pause" : "Play";
    std::vector<Controls::Item> items;
    if (page_ == Page::cases) {
        items = {{"Select a case","Up / Down"},{"Open it","Enter",SDL_SCANCODE_RETURN},
                 {"Show other cases","Left / Right",SDL_SCANCODE_RIGHT},
                 {"Order","O",SDL_SCANCODE_O,by_difference_ ? "Most different" : "As checked"}};
    } else {
        items = {{play,"Space",SDL_SCANCODE_SPACE},{"Speed","S",SDL_SCANCODE_S,speed_labels[speed_]},
                 {"One step","Left / Right"},{"One image","Page Up / Down"},{"First / last step","Home / End"},
                 {"First difference","D",SDL_SCANCODE_D},{"Next contact","C",SDL_SCANCODE_C},
                 {"Next case","Up / Down",SDL_SCANCODE_DOWN},
                 {"Cameras","V",SDL_SCANCODE_V,live_ ? "At this step" : "As received"},
                 {"Details","I",SDL_SCANCODE_I,details_ ? "On" : "Off"}};
    }
    if (pairs_.size() > 1) items.push_back({"Next pair of policies","Tab",SDL_SCANCODE_TAB});
    if (!unrepeated().empty()) items.push_back({"Compare repeats","R",SDL_SCANCODE_R});
    items.push_back({"Feedback","F2",SDL_SCANCODE_F2});
    items.push_back({page_ == Page::cases ? "Close" : "All cases","Esc",SDL_SCANCODE_ESCAPE});
    controls_.menu(canvas_,items);
}

// The list

// A column for the map and one for each factor that differs between cases, as
// wide as its content. If they need too much room, the widest give way first.
std::vector<ComparisonView::Column> ComparisonView::condition_columns() {
    auto& c = canvas_;
    std::map<std::string,std::set<std::string>> levels;
    std::set<std::string> maps;
    for (const auto& entry : runs_.cases) {
        maps.insert(entry.map);
        for (const auto& [factor,level] : entry.levels) levels[factor].insert(level);
    }
    // A case without a level for a factor keeps its map as supplied.
    for (const auto& entry : runs_.cases)
        for (auto& [factor,found] : levels) if (!entry.levels.count(factor)) found.insert("-");
    const bool some = std::any_of(levels.begin(),levels.end(),[](const auto& factor) { return factor.second.size() > 1; });
    std::vector<Column> columns;
    const auto add = [&](const std::string& factor, const std::string& title, const std::set<std::string>& values) {
        int width = c.measure(title,12);
        for (const auto& value : values) width = std::max(width,c.measure(value,13));
        columns.push_back({factor,0,width+18});
    };
    add("","Map",maps);
    for (const auto& [factor,found] : levels) if (found.size() > 1 || !some) add(factor,factor,found);
    const auto total = [&](int most) {
        int sum = 0;
        for (const auto& column : columns) sum += std::min(column.width,most);
        return sum;
    };
    constexpr int least = 40;
    if (columns.size() > condition_room/least) columns.resize(condition_room/least); // the summary has the rest
    int most = condition_room;
    while (total(most) > condition_room) --most;
    int x = 0;
    for (auto& column : columns) {
        column = {column.factor,x,std::min(column.width,most)};
        x += column.width;
    }
    return columns;
}

void ComparisonView::draw_cases() {
    auto& c = canvas_;
    c.text(24,29,"Policy comparison",17,light);
    const int after = 24+c.measure("Policy comparison",17)+24, done = int(runs_.cases.size()-left_to_check_);
    if (left_to_check_) {
        c.fit(after,32,1032-after,"Replaying case "+to_string(done+1)+" of "+to_string(runs_.cases.size()),13,grey);
        c.fill({16,66,1248,2},edge);
        c.fill({16,66,int(1248*double(done)/double(runs_.cases.size())),2},light);
    } else c.fit(after,32,1032-after,headline_,13,grey);

    const auto [first,second] = pairs_[pair_];
    const bool single = first == second;
    // Which two policies the list is about. Two of them leave no choice.
    const int width = std::min(300,1256/int(pairs_.size()))-8;
    for (std::size_t i=0;i<pairs_.size() && !single;++i) {
        const Rect tab{16+(width+8)*int(i),76,width,40};
        const bool on = i == pair_;
        if (pairs_.size() > 1) {
            if (on) c.fill(tab,raised);
            c.outline(tab,on ? light : controls_.hovered(tab) ? grey : edge);
            controls_.bind(tab,SDL_Scancode(pick_pair+int(i)));
        }
        const std::string names[] = {runs_.policies[pairs_[i].first],runs_.policies[pairs_[i].second]};
        const int room = width-70, full[] = {c.measure(names[0],13),c.measure(names[1],13)};
        // Cut the longer name first, and both only when neither would fit.
        int cut[] = {full[0],full[1]};
        if (full[0]+full[1] > room)
            for (int side : {0,1}) cut[side] = std::min(full[side],std::max(room/2,room-full[1-side]));
        int x = tab.x+12;
        for (int side : {0,1}) {
            c.circle(x+4,tab.y+19,4,color(policy_tones[side ? pairs_[i].second : pairs_[i].first]));
            c.fit(x+14,tab.y+13,cut[side],names[side],13,on ? light : grey);
            x += cut[side]+30;
        }
    }

    std::array<std::size_t,5> counts{runs_.cases.size()};
    for (std::size_t i=0;i<results_.size();++i) if (checked_[i]) ++counts[std::size_t(results_[i].kind)+1];
    int x = table.x;
    for (int i=0;i<int(filter_labels.size());++i) {
        if (single && i && i != int(Filter::excluded)) continue;
        const std::string label = filter_labels[i], count = to_string(counts[i]);
        const Rect chip{x,table.y,c.measure(label,13)+c.measure(count,13)+34,34};
        const bool on = i == int(filter_), any = counts[i];
        if (on) c.fill(chip,raised);
        c.outline(chip,any && controls_.hovered(chip) ? grey : on ? light : edge);
        c.text(chip.x+12,chip.y+10,label,13,any ? light : grey);
        c.right(chip.x+chip.w-12,chip.y+10,count,13,grey);
        if (any) controls_.bind(chip,SDL_Scancode(pick_filter+i));
        x += chip.w+8;
    }

    if (columns_.empty()) columns_ = condition_columns();
    constexpr int outcome_width = 170;
    const int outcomes = table.x+12+condition_room, right = table.x+table.w-20;
    const int head = first_row_y-26;
    for (const auto& column : columns_) c.fit(table.x+16+column.x,head,column.width-12,column.factor.empty() ? "Map" : column.factor,12,grey);
    for (int side=0;side<(single ? 1 : 2);++side) {
        const auto policy = side ? second : first;
        c.circle(outcomes+side*outcome_width+4,head+7,4,color(policy_tones[policy]));
        c.fit(outcomes+side*outcome_width+16,head,outcome_width-24,runs_.policies[policy],12,grey);
    }
    if (!single) {
        c.right(right-78,head,"Differ at",12,grey);
        c.right(right,head,"Apart",12,grey);
    }
    for (int i=0;i<visible_rows && first_row_+std::size_t(i)<rows_.size();++i) {
        const auto index = rows_[first_row_+std::size_t(i)];
        const auto& entry = runs_.cases[index];
        const Rect row{table.x,first_row_y+i*row_height,table.w-12,row_height};
        const bool on = index == selected_;
        if (on || controls_.hovered(row)) c.fill(row,on ? raised : panel);
        if (on) c.fill({row.x,row.y,2,row.h},light);
        controls_.bind(row,SDL_Scancode(pick_row+i));
        const int y = row.y+10;
        if (!entry.warnings.empty()) c.circle(row.x+8,y+6,2,gold);
        for (const auto& column : columns_) {
            const auto level = entry.levels.find(column.factor);
            const bool given = column.factor.empty() || level != entry.levels.end();
            c.fit(row.x+16+column.x,y,column.width-12,column.factor.empty() ? entry.map : given ? level->second : "-",13,given ? light : grey);
        }
        if (!checked_[index]) {
            c.text(outcomes,y,"Waiting",13,grey);
            continue;
        }
        for (int side=0;side<(single ? 1 : 2);++side) {
            const auto& series = entry.series[side ? second : first];
            const int at = outcomes+side*outcome_width;
            const bool counts_for = series.result();
            if (!counts_for || series.ending == Ending::contact) c.circle(at+4,y+6,3,counts_for ? coral : gold);
            c.fit(at+16,y+1,outcome_width-18,first_clause(series_outcome(series)),12,counts_for ? light : gold);
        }
        if (single) continue;
        const auto& result = results_[index];
        const bool differs = result.differs_at.has_value();
        c.right(right-78,y,differs ? decimal_text(*result.differs_at,2)+" s" : "-",13,differs ? light : grey);
        c.right(right,y,differs ? decimal_text(result.apart,2)+" U" : "-",13,differs ? light : grey);
    }
    if (rows_.size() > visible_rows) {
        const int track = visible_rows*row_height, thumb = std::max(20,track*visible_rows/int(rows_.size()));
        const int span = int(rows_.size())-visible_rows;
        c.fill({table.x+table.w-6,first_row_y+int((track-thumb)*double(first_row_)/span),3,thumb},grey);
    }
    const int y = first_row_y+visible_rows*row_height+18;
    const Rect order{table.x,y-2,248,38};
    key_button(c,controls_,order,by_difference_ ? "Most different first" : "As checked","O",SDL_SCANCODE_O);
    if (const auto& unusable = runs_.record.at("check").at("unusable"); !unusable.empty())
        c.fit(order.x+order.w+16,y+10,520,plural(unusable.size(),"case")+" of the check could not be driven",13,grey);
    draw_summary(summary);
}

// The same plan as on the overview sheet, from the same function.
void ComparisonView::draw_plan_picture(Rect box, bool results) {
    auto& c = canvas_;
    if (!plan_ && entry().start) {
        const ImageSize size{box.w,box.h};
        std::vector<PlanDrive> drives;
        auto view = plan_view_;
        if (!results) {
            // Both ways in full, dimmed. What has been driven goes on top.
            const auto dim = [](int value) { return (3*value+7*36)/10; }; // towards the grey of the floor
            for (int side : {0,1})
                if (const auto* drive = drives_.drive(side)) {
                    const auto full = tone(side);
                    drives.push_back({{dim(full.r),dim(full.g),dim(full.b)},drive->path,{},{},false});
                }
        } else {
            std::vector<const std::vector<Vec>*> paths;
            for (std::size_t policy=0;policy<runs_.policies.size();++policy)
                if (const auto* run = entry().series[policy].result()) {
                    const auto& drive = *run->measured;
                    drives.push_back({policy_tones[policy],drive.path,drive.contacts,drive.end});
                    paths.push_back(&drive.path);
                }
            const std::vector<Vec> spawn{entry().start->pose.position};
            if (paths.empty()) paths.push_back(&spawn);
            view = plan_view(paths,2*body_half_length*body_scale(*entry().start),size);
        }
        const auto picture = draw_floor_plan(*entry().start,drives,view,size);
        plan_ = c.texture(size.width,size.height,SDL_PIXELFORMAT_RGB24);
        if (SDL_UpdateTexture(plan_.get(),nullptr,picture.rgb.data(),3*size.width) < 0) throw std::runtime_error(SDL_GetError());
    }
    if (plan_) c.image(plan_.get(),box);
    else c.fill(box,panel);
}

void ComparisonView::draw_summary(Rect box) {
    auto& c = canvas_;
    const auto& entry = this->entry();
    c.fit(box.x,box.y,box.w,entry.map,17,light);
    int y = box.y+26;
    for (const auto& line : c.wrap(levels_text(entry.levels),12,box.w)) {
        if (y > box.y+80) break;
        c.text(box.x,y,line,12,grey);
        y += 18;
    }
    // Three or four exclusions need the room more than the plan does.
    const bool crowded = checked_[selected_] &&
        std::count_if(entry.series.begin(),entry.series.end(),[](const Series& series) { return !series.result(); }) > 2;
    const Rect plan{box.x,y+28,box.w,crowded ? 170 : 238};
    if (!checked_[selected_]) {
        c.fill(plan,panel);
        c.center(plan,"Replaying this case",13,grey);
        return;
    }
    draw_plan_picture(plan,true);
    if (!entry.start) c.center(plan,"No drive can be replayed",13,grey);
    evaluator_frame(c,plan);
    y = plan.y+plan.h+16;
    const int bottom = box.y+box.h-56;
    // A short answer beside the title. The reason behind it takes the full width.
    const std::size_t most = crowded ? 2 : 4;
    const auto note = [&](Color mark, const std::string& title, const std::string& text, Color tone) {
        const auto write = [&](const std::string& part, int indent) {
            auto lines = c.wrap(part,12,box.w-indent);
            if (lines.size() > most) {
                lines.resize(most);
                lines.back() += "...";
            }
            for (const auto& line : lines) {
                if (y+18 > bottom) return;
                c.fit(box.x+indent,y+1,box.w-indent,line,12,tone);
                y += 17;
            }
        };
        if (y+18 > bottom) return;
        c.circle(box.x+4,y+7,4,mark);
        c.fit(box.x+16,y,124,title,13,light);
        const auto end = std::min(text.find(". "),text.size());
        write(text.substr(0,end),146);
        if (end < text.size()) write(text.substr(end+2),16);
        y += 6;
    };
    if (!entry.warnings.empty()) {
        std::string text;
        for (const auto& code : entry.warnings) text += (text.empty() ? "" : ", ")+code;
        note(gold,"Warning","Start: "+text,gold);
    }
    const auto shown = pairs_[pair_];
    for (std::size_t policy=0;policy<runs_.policies.size();++policy) {
        const auto& series = entry.series[policy];
        const bool listed = policy == shown.first || policy == shown.second;
        note(color(policy_tones[policy]),runs_.policies[policy],outcome_text(series),
             series.result() ? (listed ? light : grey) : gold);
    }
    if (!left_to_check_)
        for (const auto& change : contact_changes(runs_,entry.map,shown.first,shown.second))
            for (const auto& line : c.wrap(entry.map+": contact "+change,12,box.w)) {
                if (y+18 > bottom) break;
                c.text(box.x,y+1,line,12,grey);
                y += 17;
            }
    const bool repeats = !unrepeated().empty();
    const Rect open{box.x,box.y+box.h-44,repeats ? 132 : box.w,44};
    key_button(c,controls_,open,repeats ? "Open" : "Open cameras","Enter",SDL_SCANCODE_RETURN);
    if (repeats) key_button(c,controls_,{open.x+140,open.y,box.w-140,44},"Compare repeats","R",SDL_SCANCODE_R);
}

// Two drives

void ComparisonView::draw_drives() {
    auto& c = canvas_;
    controls_.button(c,{16,20,96,40},"<  Cases",SDL_SCANCODE_ESCAPE);
    const bool repeats = !unrepeated().empty();
    const int room = repeats ? 530 : 690;
    c.fit(128,20,room,entry().map,17,light);
    c.fit(128,44,room,levels_text(entry().levels),12,grey);
    if (repeats) key_button(c,controls_,{674,20,150,40},"Repeats","R",SDL_SCANCODE_R,repeats_of_.has_value());
    const auto row = std::size_t(std::find(rows_.begin(),rows_.end(),selected_)-rows_.begin());
    controls_.button(c,{844,20,40,40},"<",SDL_SCANCODE_UP);
    c.center({884,20,100,40},to_string(row+1)+" / "+to_string(rows_.size()),13,grey);
    controls_.button(c,{984,20,40,40},">",SDL_SCANCODE_DOWN);
    if (!checked_[selected_]) {
        c.center({0,300,Canvas::width,40},"Replaying this case",15,grey);
        return;
    }
    if (!charted_) make_chart();
    for (int side : {0,1}) draw_pane(side,pane_boxes[side]);
    draw_plan(plan_box);
    draw_chart(chart);
    draw_transport(transport_y);
}

void ComparisonView::draw_pane(int side, Rect box) {
    auto& c = canvas_;
    auto& pane = panes_[side];
    const auto& series = entry().series[sides_[side].policy];
    const auto* drive = drives_.drive(side);
    const int right = box.x+box.w;

    // Who drove, and how it ended for the evaluator.
    c.circle(box.x+5,box.y+8,5,tone(side));
    const auto name = side_name(side);
    const auto outcome = outcome_text(series);
    const int wide = c.measure(outcome,12), named = std::min(c.measure(name,15),box.w-56-std::min(wide,280));
    c.fit(box.x+20,box.y,named,name,15,light);
    const int from = box.x+20+named+24;
    c.circle(std::max(from,right-wide-12),box.y+8,3,gold);
    c.fit(std::max(from+10,right-wide),box.y+2,right-from-10,outcome,12,series.result() ? grey : gold);

    const Rect screen{box.x,box.y+26,box.w,details_ ? 312 : 408};
    if (!drive) {
        c.fill(screen,panel);
        c.center(screen,sides_[0].policy == sides_[1].policy ? "No other drive differs" : "No drive to show",13,grey);
        return;
    }
    const auto& image = entry().image;
    const auto wish = wanted(side,position_);
    if (!wish) {
        // Returning from a preview of a drive with no delivered image.
        pane.shown.reset();
        pane.pixels.reset();
    } else if (const auto pixels = pictures_.find(*wish); pixels && pane.shown != wish) {
        if (!pane.texture || pane.size.width != image.width || pane.size.height != image.height)
            pane.texture = c.texture(image.width,image.height,SDL_PIXELFORMAT_RGB24);
        pane.size = {image.width,image.height};
        if (SDL_UpdateTexture(pane.texture.get(),nullptr,pixels->data(),3*image.width) < 0) throw std::runtime_error(SDL_GetError());
        pane.shown = wish;
        pane.pixels = pixels;
    }
    const double scale = std::min(double(screen.w)/image.width,double(screen.h)/image.height);
    const int w = int(std::lround(scale*image.width)), h = int(std::lround(scale*image.height));
    const Rect raster{screen.x+(screen.w-w)/2,screen.y+(screen.h-h)/2,w,h};
    if (pane.shown) c.image(pane.texture.get(),raster);
    else c.fill(raster,panel);

    // The steering lies under the picture, so left is left in both. The
    // filled mark is the command, the open one the response of the car.
    const auto now = moment_at(drive->tape,runs_.steps,runs_.delay,position_);
    const auto* car = this->car(side);
    const auto response = car ? car->applied_input() : Input{false,false,0,0};
    const int gauge = screen.y+screen.h+9, middle = raster.x+raster.w/2, reach = raster.w/2-8;
    c.fill({raster.x,gauge-1,raster.w,2},edge);
    c.fill({middle-1,gauge-5,2,10},grey);
    const auto mark = [&](double left) { return middle-int(std::lround(left*reach)); };
    if (car) {
        c.circle(mark(response.steering),gauge,6,grey);
        c.circle(mark(response.steering),gauge,4,ink);
    }
    if (now.command) c.circle(mark(now.command->steering),gauge,4,tone(side));

    // What the picture is. It names its own step even while another one is
    // on its way.
    int y = gauge+16;
    const auto& frames = drive->tape.lockstep()->frames;
    if (pane.shown) {
        const auto state = pane.shown->state;
        const auto at = std::lower_bound(frames.begin(),frames.end(),state);
        const bool received = at != frames.end() && *at == state;
        const auto title = received ? "Image "+to_string(at-frames.begin()+1)+" of "+to_string(frames.size()) : "Preview";
        const auto& match = start_matches_[selected_];
        const bool late = pane.shown != wish;
        const std::string source = late ? "Waiting for the next picture" : !received ? "Not sent to the policy" :
                                   !match || *match ? "Reconstructed" : "Start image differs";
        const Color shade = late || !received ? gold : !match ? grey : *match ? mint : coral;
        c.text(box.x,y,title,13,light);
        const auto age = now.state > state ? ", "+plural(now.state-state,"step")+" ago" : "";
        const int from = box.x+c.measure(title,13)+14;
        c.fit(from,y,right-c.measure(source,12)-24-from,"step "+to_string(state)+age,13,grey);
        c.right(right,y,source,12,late || shade.r == mint.r ? grey : shade);
        c.circle(right-c.measure(source,12)-10,y+7,3,shade);
    } else if (frames.empty()) c.text(box.x,y,"No image was delivered",13,grey);
    else c.text(box.x,y,car ? "Reconstructing the image" : "Replaying step "+to_string(pane.states->known())+" of "+to_string(drive->tape.size()),13,grey);

    if (details_) return draw_details(side,{box.x,y+22,box.w,box.y+box.h-y-22});
    y += 24;
    const auto line = [&](const char* title, const std::string& value, const std::string& before, const std::string& note) {
        c.text(box.x,y,title,13,grey);
        c.text(box.x+100,y,value,13,light);
        const int from = box.x+112+c.measure(value,13);
        if (from+c.measure(note,12) <= right) c.right(right,y+1,note,12,grey);
        if (from+c.measure(before,12)+12 <= right-c.measure(note,12)) c.text(from,y+1,before,12,grey);
        y += 22;
    };
    const auto* other = drives_.drive(1-side);
    const auto there = other ? moment_at(other->tape,runs_.steps,runs_.delay,position_).command : std::nullopt;
    if (now.command) {
        // Two commands that differ must never read the same.
        int digits = there ? telling_digits(*now.command,*there) : 2;
        const bool turned = now.previous && !same_command(*now.previous,*now.command);
        if (turned) digits = std::max(digits,telling_digits(*now.previous,*now.command));
        line("Command",command_text(*now.command,digits),turned ? "was "+command_text(*now.previous,digits) : "",
             !now.source ? "before the first action" : (now.waiting() ? "still from image " : "from image ")+to_string(*now.source+1));
    } else line("Command","none","","the drive ended at step "+to_string(now.state));
    if (car) {
        const auto speed = car->fidelity_state().applied_speed;
        line("Response",steering_text(response.steering)+"  "+decimal_text(std::abs(speed) < .005 ? 0 : speed,2)+" U/s","",
             now.state ? "after step "+to_string(now.state) : "at rest");
    } else line("Response","...","","");
}

// Three columns by who can know: the policy, the car and the evaluator.
void ComparisonView::draw_details(int side, Rect box) {
    auto& c = canvas_;
    const auto& drive = *drives_.drive(side);
    const auto now = moment_at(drive.tape,runs_.steps,runs_.delay,position_);
    constexpr int stride = 18;
    constexpr int widths[] = {140,276,176}, space = 12;
    int width = 0, x = box.x, y = box.y;
    const auto group = [&](int column, const char* title, Color shade) {
        width = widths[column];
        x = box.x+(column ? widths[0]+space : 0)+(column > 1 ? widths[1]+space : 0);
        y = box.y+4;
        c.fill({x,box.y,width,1},edge);
        c.circle(x+4,y+10,3,shade);
        c.text(x+14,y+3,title,12,light);
        y += 22;
    };
    const auto row = [&](const char* title, const std::string& value) {
        c.text(x,y,title,12,grey);
        c.right(x+width,y,value,12,light);
        y += stride;
    };
    const auto command = [](const std::optional<Input>& input) { return input ? command_text(*input,3) : std::string("none"); };
    const auto& image = entry().image;
    const auto& lens = entry().start->configuration.projection;
    group(0,"Camera",mint);
    row("Size",to_string(image.width)+" x "+to_string(image.height));
    row("JPEG",decimal_text(image.quality,2));
    row("Render",rendering_name(image.rendering));
    row("Lens",lens.fisheye_fov_degrees > 0 ? decimal_text(lens.fisheye_fov_degrees,0)+" fisheye" : decimal_text(lens.vertical_fov_degrees,0)+" deg");
    const auto& match = start_matches_[selected_];
    row("Start",!match ? "unchecked" : *match ? "verified" : "differs");
    row("Delay",plural(runs_.delay,"step"));
    group(1,"Car",light);
    row("Before",command(now.previous));
    row("Command",command(now.command));
    const auto* car = this->car(side);
    if (!car) return;
    const auto motion = car->fidelity_state();
    row("Response",command(now.state ? std::optional(car->applied_input()) : std::nullopt));
    row("Speed",decimal_text(motion.applied_speed,3)+" U/s");
    if (motion.lag_remaining_ms > 0) row("Motor lag left",decimal_text(motion.lag_remaining_ms,0)+" ms");
    group(2,"Evaluator",gold);
    const auto p = car->pose.position, d = car->pose.direction;
    row("Gap",car->last_step.contact_limited ? "contact" : decimal_text(nearest(*car).gap,3)+" U");
    row("X, Z",decimal_text(p.x,3)+", "+decimal_text(p.z,3));
    row("Heading",decimal_text(std::atan2(d.z,d.x),3)+" rad");
    row("Contacts",to_string(std::upper_bound(drive.contacts.begin(),drive.contacts.end(),now.state)-drive.contacts.begin()));
    if (car->tracks_objects()) row("Item shifts",to_string(car->object_motion().revision));
}

// Both ways from above, with the part that has been driven on top.
void ComparisonView::draw_plan(Rect box) {
    auto& c = canvas_;
    draw_plan_picture(box,false);
    c.clip(&box);
    // The latest part is enough on a long drive. The rest stays visible below.
    constexpr std::ptrdiff_t most = 1200;
    for (int side : {0,1}) {
        const auto& way = ways_[side];
        const auto last = std::upper_bound(way.states.begin(),way.states.end(),position_)-way.states.begin();
        Line trail(way.points.begin()+std::max<std::ptrdiff_t>(0,last-most),way.points.begin()+last);
        if (const auto* drive = drives_.drive(side)) trail.push_back(on_plan(drive->path[std::min(position_,drive->tape.size())]));
        c.stroke(trail,side ? 1.6f : 4.f,faded(tone(side),side ? 255 : 170));
    }
    for (int side : {0,1}) {
        const auto* drive = drives_.drive(side);
        if (!drive) continue;
        const auto& contacts = drive->contacts;
        const auto passed = std::upper_bound(contacts.begin(),contacts.end(),position_);
        for (auto at=passed-std::min<std::ptrdiff_t>(100,passed-contacts.begin());at!=passed;++at) {
            const auto p = on_plan(drive->path[*at]);
            c.circle(int(std::lround(p.x)),int(std::lround(p.y)),3,coral);
        }
        const auto* car = this->car(side);
        if (!car) continue;
        const double scale = body_scale(*car), l = body_half_length*scale, w = body_half_width*scale;
        const auto corner = [p=car->pose.position,d=car->pose.direction,this](double ahead, double left) {
            return on_plan({p.x+ahead*d.x+left*d.z,p.z+ahead*d.z-left*d.x});
        };
        const auto shade = car->last_step.contact_limited ? coral : tone(side);
        const float width = side ? 1.4f : 2.4f;
        c.stroke({corner(l,w),corner(-l,w),corner(-l,-w),corner(l,-w),corner(l,w)},width,shade);
        c.stroke({corner(.25*l,.55*w),corner(.75*l,0),corner(.25*l,-.55*w)},width,shade);
    }
    c.clip(nullptr);
    evaluator_frame(c,box);
}

int ComparisonView::chart_x(std::size_t state) const {
    return chart.x+int(std::lround(double(chart.w)*double(state)/double(std::max<std::size_t>(1,drives_.end()))));
}

SDL_FPoint ComparisonView::on_plan(Vec p) const {
    const double pixels = plan_box.w/plan_view_.width;
    return {float(plan_box.x+plan_box.w/2.+(p.x-plan_view_.center.x)*pixels),float(plan_box.y+plan_box.h/2.+(p.z-plan_view_.center.z)*pixels)};
}

// A value from -1 to 1 that holds for each whole step.
template<class Value>
ComparisonView::Trace ComparisonView::trace(std::size_t steps, int middle, int reach, Value&& value) const {
    const double scale = double(chart.w)/double(std::max<std::size_t>(1,drives_.end()));
    Trace result;
    if (scale < 1) {
        // The range in each pixel column, joined to where the last one ended.
        float last = 0;
        for (std::size_t i=0;i<steps;) {
            const int column = int(scale*double(i));
            float low = float(value(i)), high = low;
            if (!result.columns.empty()) {
                low = std::min(low,last);
                high = std::max(high,last);
            }
            for (;i<steps && int(scale*double(i)) == column;++i) {
                last = float(value(i));
                low = std::min(low,last);
                high = std::max(high,last);
            }
            const int top = middle-int(std::lround(float(reach)*high)), bottom = middle-int(std::lround(float(reach)*low));
            result.columns.push_back({chart.x+column,top,1,bottom-top+1});
        }
        return result;
    }
    auto& line = result.line;
    for (std::size_t i=0;i<steps;++i) {
        const float x = chart.x+float(scale*double(i)), y = float(middle)-float(reach)*float(value(i));
        if (!line.empty() && line.back().y == y) continue;
        if (!line.empty()) line.push_back({x,line.back().y});
        line.push_back({x,y});
    }
    if (!line.empty()) line.push_back({chart.x+float(scale*double(steps)),line.back().y});
    return result;
}

void ComparisonView::draw_trace(const Trace& trace, int width, Color color) {
    canvas_.stroke(trace.line,float(width),color);
    if (trace.columns.empty()) return;
    auto columns = trace.columns;
    for (auto& column : columns) {
        column.y -= width/2;
        column.h += width-1;
    }
    canvas_.fill(columns,color);
}

void ComparisonView::make_chart() {
    const double scale = double(chart.w)/double(std::max<std::size_t>(1,drives_.end()));
    for (int side : {0,1}) {
        const auto* drive = drives_.drive(side);
        if (!drive) continue;
        auto& way = ways_[side];
        const auto& tape = drive->tape;
        way.steering = trace(tape.size(),chart.y+21,20,[&](std::size_t i) { return tape.input_at(i).steering; });
        way.duty = trace(tape.size(),chart.y+52,8,[&](std::size_t i) {
            const auto input = tape.input_at(i);
            return input.throttle*(int(input.forward)-int(input.reverse));
        });
        for (std::size_t i=0;i<drive->path.size();++i) {
            const auto p = on_plan(drive->path[i]);
            if (!way.points.empty() && std::hypot(p.x-way.points.back().x,p.y-way.points.back().y) < 1) continue;
            way.points.push_back(p);
            way.states.push_back(i);
        }
        // Only the first contact crosses the chart. Many more would hide it.
        for (const auto at : drive->contacts)
            if (const int x = chart_x(at)-1; way.contacts.empty() || way.contacts.back().x != x)
                way.contacts.push_back({x,chart.y-6,3,way.contacts.empty() ? chart.h+2 : 7});
    }
    double widest = 0;
    for (std::size_t i=0;drives_.apart(i);++i) widest = std::max(widest,*drives_.apart(i));
    for (std::size_t i=0;drives_.apart(i);++i) {
        const float x = chart.x+float(scale*double(i)), y = chart.y+chart.h-1-float(widest > 0 ? 16**drives_.apart(i)/widest : 0);
        if (apart_.empty() || x-apart_.back().x >= 1) apart_.push_back({x,y});
        else apart_.back().y = std::min(apart_.back().y,y);
    }
    charted_ = true;
}

void ComparisonView::draw_chart(Rect box) {
    auto& c = canvas_;
    // How the two compare at this point.
    const auto* a = drives_.drive(0);
    const auto* b = drives_.drive(1);
    int x = clock_x;
    const auto field = [&](const char* title, const std::string& value, bool truth = false) {
        if (truth) {
            c.circle(x+3,status_y+7,3,gold);
            x += 12;
        }
        c.text(x,status_y,title,13,grey);
        x += c.measure(title,13)+10;
        c.text(x,status_y,value,13,light);
        x += c.measure(value,13)+34;
    };
    if (a && b) {
        const auto images = same_images(), commands = same_commands();
        field(live_ ? "Views" : "Images",!images ? "..." : *images ? "same" : "different");
        field("Commands",!commands ? "ended" : *commands ? "same" : "different");
        const auto apart = drives_.apart(position_);
        field("Apart",apart ? decimal_text(*apart,3)+" U" : "ended",true);
    }
    c.right(clock_right,status_y,"step "+to_string(position_)+" / "+to_string(drives_.end())+"   "+
            decimal_text(double(position_)/fps())+" s",13,light);
    const auto [title,detail,shade] = event();
    if (shade.a) c.circle(clock_x+4,event_y+7,4,shade);
    const int start = clock_x+(shade.a ? 16 : 0), width = std::min(c.measure(title,13),540);
    const int after = start+width+(title.empty() ? 0 : 16);
    c.fit(start,event_y,width,title,13,light);
    c.fit(after,event_y,clock_right-after,detail,13,grey);

    const auto differs = drives_.differs();
    const int steer = box.y+21, duty = box.y+52;
    c.line(box.x,steer,box.x+box.w,steer,edge);
    c.line(box.x,duty+8,box.x+box.w,duty+8,edge);
    c.line(box.x,box.y+box.h-1,box.x+box.w,box.y+box.h-1,edge);
    c.text(clock_x,steer-6,"Steering",11,grey);
    c.text(clock_x,duty-4,"Throttle",11,grey);
    c.circle(clock_x+3,box.y+box.h-8,3,gold);
    c.text(clock_x+12,box.y+box.h-14,"Apart",11,grey);
    for (int side : {0,1}) {
        auto& way = ways_[side];
        const auto shade = faded(tone(side),side ? 255 : 150);
        draw_trace(way.steering,side ? 2 : 5,shade);
        draw_trace(way.duty,side ? 2 : 5,shade);
        // The steering of the car itself can lag behind the command.
        const auto& states = panes_[side].states;
        if (!details_ || !states || states->known() < drives_.drive(side)->tape.size()) continue;
        if (way.response.empty())
            way.response = trace(states->known(),steer,20,[&](std::size_t i) { return states->responses()[i+1].steering; });
        draw_trace(way.response,1,faded(light,170));
    }
    c.stroke(apart_,1.5f,light);
    // Exposures, unless they would merge into a bar.
    if (double(box.w)*double(runs_.steps)/double(std::max<std::size_t>(1,drives_.end())) >= 4)
        for (std::size_t i=0;i<=drives_.end();i+=runs_.steps) c.fill({chart_x(i),box.y-4,1,4},grey);
    if (differs) c.fill({chart_x(*differs),box.y-6,2,box.h+2},faded(light,120));
    for (const auto& way : ways_) c.fill(way.contacts,faded(coral,190));
    const int cursor = chart_x(position_);
    c.fill({cursor-1,box.y-8,2,box.h+6},light);
    c.circle(cursor,box.y-8,5,light);
}

// What makes this position special, if anything does.
ComparisonView::Event ComparisonView::event() const {
    const auto *a = drives_.drive(0), *b = drives_.drive(1);
    const auto differs = drives_.differs();
    if (differs && position_ == *differs) {
        const auto seen = moment_at(a->tape,runs_.steps,runs_.delay,position_).image.value_or(0)+1;
        return {"First different command","Both drives followed the same controls up to image "+to_string(seen),light};
    }
    std::string hit, travel;
    for (int side : {0,1}) {
        const auto* car = this->car(side);
        if (!car || car->frame != position_ || !car->last_step.contact_limited) continue;
        hit += (hit.empty() ? "" : " and ")+side_name(side);
        travel += (travel.empty() ? "" : " and ")+decimal_text(100*car->last_step.travel_fraction,1)+"%";
    }
    if (!hit.empty()) return {"Contact: "+hit,travel+" of intended travel on this step",coral};
    for (int side : {0,1}) {
        const auto* drive = drives_.drive(side);
        if (!drive || position_ < drive->tape.size() || run(side)->complete()) continue;
        return {side_name(side)+" failed"+(position_ == drive->tape.size() ? " here" : ""),run(side)->record.value("reason",std::string()),gold};
    }
    if (differs && position_ < *differs)
        return {"","Commands first differ in "+plural(*differs-position_,"step"),{}};
    if (!a || !b || differs) return {};
    if (drives_.shared() < drives_.end()) return {"","Same commands while both drives last",{}};
    // The runner hashed every image, time and action of a complete drive.
    const auto x = run(0)->record.value("digest",Json()), y = run(1)->record.value("digest",Json());
    if (x.is_null() || y.is_null()) return {"","Same commands throughout",{}};
    if (x == y) return {"","Same commands throughout. The recorded drive digests also match",{}};
    return {"Drive digests differ","The applied commands agree",gold};
}

void ComparisonView::draw_transport(int y) {
    auto& c = canvas_;
    controls_.button(c,{clock_x,y,76,40},playing_ ? "Pause" : "Play",SDL_SCANCODE_SPACE,playing_);
    controls_.button(c,{clock_x+84,y,60,40},speed_labels[speed_],SDL_SCANCODE_S);
    int x = clock_x+160;
    for (const auto& [label,action] : {std::pair{"<<",SDL_SCANCODE_PAGEUP},{"<",SDL_SCANCODE_LEFT},
                                       {">",SDL_SCANCODE_RIGHT},{">>",SDL_SCANCODE_PAGEDOWN}}) {
        controls_.button(c,{x,y,40,40},label,action);
        x += 44;
    }
    x += 12;
    if (drives_.differs() || drives_.landing())
        key_button(c,controls_,{x,y,194,40},drives_.differs() ? "First difference" : "First ending","D",SDL_SCANCODE_D);
    if (drives_.next_contact(0)) key_button(c,controls_,{x+202,y,122,40},"Contact","C",SDL_SCANCODE_C);
    key_button(c,controls_,{clock_right-280,y,160,40},live_ ? "At this step" : "As received","V",SDL_SCANCODE_V,live_);
    key_button(c,controls_,{clock_right-112,y,112,40},"Details","I",SDL_SCANCODE_I,details_);
}

void ComparisonView::scrub(int x) {
    const double share = std::clamp(double(x-chart.x)/chart.w,0.,1.);
    seek(std::size_t(std::lround(share*double(drives_.end()))));
}

void ComparisonView::click(SDL_Point point, int clicks, std::uint64_t now) {
    const bool menu = controls_.open;
    const auto action = controls_.click(point);
    if (action != SDL_SCANCODE_UNKNOWN) {
        key(action,now);
        if (!menu && clicks > 1 && action >= pick_row && action < pick_filter) open();
        return;
    }
    const Rect clock{chart.x-10,chart.y-14,chart.w+20,transport_y-chart.y+8};
    if (page_ == Page::drives && SDL_PointInRect(&point,&clock)) {
        dragging_ = true;
        scrub(point.x);
    }
}
}
