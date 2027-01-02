#include "lab/desktop/comparison_view.hpp"
#include "lab/clearance.hpp"
#include "lab/comparison_report.hpp"
#include "lab/feedback_state.hpp"
#include "lab/files.hpp"
#include "lab/sha256.hpp"
#include <algorithm>
#include <iostream>
#include <numeric>
#include <set>

namespace sim::lab {
namespace {
using namespace palette;
using std::to_string;
constexpr std::array<const char*,5> filter_names{"all","contact","commands","same","excluded"};
}

Pictures::Pixels Pictures::find(const PictureName& name) {
    const auto entry = entries_.find(name);
    if (entry == entries_.end()) return nullptr;
    entry->second.used = ++uses_;
    return entry->second.rgb;
}

void Pictures::add(const PictureName& name, std::vector<unsigned char> rgb) {
    bytes_ += rgb.size();
    auto& entry = entries_[name];
    if (entry.rgb) bytes_ -= entry.rgb->size();
    entry = {std::make_shared<const std::vector<unsigned char>>(std::move(rgb)),++uses_};
    while (bytes_ > max_bytes && entries_.size() > 1) {
        const auto oldest = std::min_element(entries_.begin(),entries_.end(),[](const auto& a, const auto& b) {
            return a.second.used < b.second.used;
        });
        bytes_ -= oldest->second.rgb->size();
        entries_.erase(oldest);
    }
}

ComparisonView::ComparisonView(SDL_Renderer* display, std::filesystem::path directory, std::filesystem::path saves,
                               std::shared_ptr<const AssetCatalog> assets, std::unique_ptr<Renderer> renderer)
    : canvas_(display), feedback_(display,std::clog), saves_(std::move(saves)), assets_(std::move(assets)),
      runs_(read_policy_record(directory)), checker_(runs_,std::move(directory),assets_), views_(std::move(renderer)),
      checked_(runs_.cases.size()), left_to_check_(runs_.cases.size()), other_runs_(runs_.cases.size()), results_(runs_.cases.size()),
      start_matches_(runs_.cases.size()) {
    for (std::size_t a=0;a<runs_.policies.size();++a)
        for (auto b=a+1;b<runs_.policies.size();++b) pairs_.push_back({a,b});
    if (pairs_.empty()) pairs_.push_back({0,0}); // one policy can still be compared with its repeats
    arrange();
    feedback_.event(0,"inspect",navigation());
}

const PolicyRun* ComparisonView::run(int side) const {
    const auto& [policy,index] = sides_[side];
    return index ? &entry().series[policy].runs[*index] : nullptr;
}

const World* ComparisonView::car(int side) const {
    const auto* drive = drives_.drive(side);
    const auto& here = panes_[side].here;
    return drive && here && here->frame == std::min(position_,drive->tape.size()) ? &*here : nullptr;
}

std::optional<bool> ComparisonView::same_images() const {
    const auto &a = panes_[0], &b = panes_[1];
    if (!a.shown || !b.shown || a.shown != wanted(0,position_) || b.shown != wanted(1,position_)) return std::nullopt;
    return a.pixels == b.pixels || *a.pixels == *b.pixels;
}

std::optional<bool> ComparisonView::same_commands() const {
    std::array<std::optional<Input>,2> commands;
    for (int side : {0,1})
        if (const auto* drive = drives_.drive(side)) commands[side] = moment_at(drive->tape,runs_.steps,runs_.delay,position_).command;
    return commands[0] && commands[1] ? std::optional(same_command(*commands[0],*commands[1])) : std::nullopt;
}

std::string ComparisonView::side_name(int side) const {
    const auto& [policy,index] = sides_[side];
    // Name the repeat where it matters.
    return runs_.policies[policy]+(index && (*index || sides_[0].policy == sides_[1].policy) ? ", drive "+to_string(*index+1) : "");
}

Color ComparisonView::tone(int side) const {
    if (side && sides_[0].policy == sides_[1].policy) return light;
    return color(policy_tones[sides_[side].policy]);
}

double ComparisonView::fps() const { return entry().start ? entry().start->configuration.fps : 60; }

// The list

void ComparisonView::take_cases() {
    for (auto& [index,entry] : checker_.take()) {
        runs_.cases[index] = std::move(entry);
        for (const auto& series : runs_.cases[index].series)
            other_runs_[index].push_back(series.repeat && series.repeat->same ? std::nullopt : different_run(series));
        checked_[index] = true;
        --left_to_check_;
        results_[index] = contrast(runs_.cases[index],pairs_[pair_].first,pairs_[pair_].second);
        dirty_ = true;
        if (page_ == Page::drives && index == selected_) open();
        if (left_to_check_) continue;
        headline_ = comparison_headline(runs_);
        arrange();
        if (!touched_) select(rows_.front());
    }
}

bool ComparisonView::passes(std::size_t index) const {
    if (filter_ == Filter::all) return true;
    if (runs_.policies.size() == 1 && filter_ != Filter::excluded) return false;
    return checked_[index] && int(results_[index].kind)+1 == int(filter_);
}

// The order of the check stays until every case is known, so that rows do not
// move while somebody reads them.
void ComparisonView::arrange() {
    std::vector<std::size_t> order(runs_.cases.size());
    std::iota(order.begin(),order.end(),std::size_t(0));
    if (by_difference_ && !left_to_check_) order = most_different(results_);
    rows_.clear();
    for (const auto index : order) if (passes(index)) rows_.push_back(index);
    if (rows_.empty()) {
        filter_ = Filter::all;
        rows_ = std::move(order);
    }
    if (std::find(rows_.begin(),rows_.end(),selected_) == rows_.end()) select(rows_.front());
    else select(selected_);
}

void ComparisonView::select(std::size_t index) {
    if (index != selected_) repeats_of_.reset();
    selected_ = index;
    if (!checked_[index]) checker_.prefer(index);
    plan_.reset();
    const auto row = std::size_t(std::find(rows_.begin(),rows_.end(),index)-rows_.begin());
    if (row < first_row_) first_row_ = row;
    if (row >= first_row_+visible_rows) first_row_ = row-visible_rows+1;
    first_row_ = std::min(first_row_,rows_.size()-std::min(rows_.size(),std::size_t(visible_rows)));
}

void ComparisonView::move_selection(int by) {
    touched_ = true;
    const auto row = int(std::find(rows_.begin(),rows_.end(),selected_)-rows_.begin());
    const auto next = rows_[std::clamp(row+by,0,int(rows_.size())-1)];
    if (next == selected_) return;
    select(next);
    if (page_ == Page::drives) open();
}

void ComparisonView::change_pair(std::size_t pair) {
    pair_ = pair%pairs_.size();
    repeats_of_.reset();
    for (std::size_t i=0;i<results_.size();++i)
        if (checked_[i]) results_[i] = contrast(runs_.cases[i],pairs_[pair_].first,pairs_[pair_].second);
    arrange();
    if (page_ == Page::drives) open();
}

// Two drives

void ComparisonView::open() {
    page_ = Page::drives;
    touched_ = true;
    playing_ = false;
    stop_.reset();
    plan_.reset();
    drives_ = {};
    for (auto& pane : panes_) {
        pane.shown.reset();
        pane.pixels.reset();
        pane.states.reset();
        pane.here.reset();
    }
    ways_ = {};
    apart_.clear();
    charted_ = false;
    position_ = 0;
    const auto [first,second] = pairs_[pair_];
    const auto& series = entry().series;
    sides_ = {Side{repeats_of_.value_or(first)},Side{repeats_of_.value_or(second)}};
    if (!checked_[selected_]) return checker_.prefer(selected_);
    sides_[0].run = shown_run(series[sides_[0].policy]);
    sides_[1].run = sides_[0].policy == sides_[1].policy ? other_runs_[selected_][sides_[1].policy] : shown_run(series[sides_[1].policy]);
    auto measured = [&](int side) { return run(side) ? &*run(side)->measured : nullptr; };
    drives_ = DrivePair(measured(0),measured(1));
    std::vector<const std::vector<Vec>*> paths;
    for (int side : {0,1}) {
        if (!drives_.drive(side)) continue;
        World start(*entry().start);
        start.epoch = new_epoch(); // tells the pictures of both drives apart
        panes_[side].states.emplace(drives_.drive(side)->tape,std::move(start));
        paths.push_back(&drives_.drive(side)->path);
    }
    if (const auto& start = entry().start) {
        // Without any drive, the plan still shows where they would have begun.
        const std::vector<Vec> spawn{start->pose.position};
        if (paths.empty()) paths.push_back(&spawn);
        plan_view_ = plan_view(paths,2*body_half_length*body_scale(*start),{plan_box.w,plan_box.h});
    }
    position_ = drives_.landing();
}

void ComparisonView::seek(std::size_t position) {
    position_ = std::min(position,drives_.end());
    playing_ = false;
    stop_.reset();
}

void ComparisonView::step_image(int by) {
    const auto steps = runs_.steps;
    if (by > 0) seek((position_/steps+1)*steps);
    else seek(position_ ? (position_-1)/steps*steps : 0);
}

// A policy that did not repeat cannot be compared with others. Its own drives
// can show where it began to differ.
std::vector<std::size_t> ComparisonView::unrepeated() const {
    std::vector<std::size_t> policies;
    const auto [first,second] = pairs_[pair_];
    for (const auto policy : std::set<std::size_t>{first,second})
        if (first != second && checked_[selected_] && other_runs_[selected_][policy]) policies.push_back(policy);
    return policies;
}

// From the two policies to the repeats of each one, and back.
void ComparisonView::compare_repeats() {
    const auto policies = unrepeated();
    if (policies.empty()) return;
    auto at = policies.begin();
    if (repeats_of_) {
        at = std::find(policies.begin(),policies.end(),*repeats_of_);
        if (at != policies.end()) ++at;
    }
    repeats_of_ = at == policies.end() ? std::nullopt : std::optional(*at);
    open();
}

void ComparisonView::restart_clock(std::uint64_t now) {
    play_from_ = position_;
    play_since_ = now;
    stop_.reset();
}

// Show a position only together with its pictures. If they take longer than
// the clock allows, the display skips ahead and never shows an old picture as
// the current one.
void ComparisonView::play(std::uint64_t now) {
    if (!playing_) return;
    if (stop_ && ready(*stop_)) {
        position_ = *stop_;
        stop_.reset();
        dirty_ = true;
    }
    if (!stop_) {
        const auto passed = now > play_since_ ? std::size_t(double(now-play_since_)/1e6*fps()*speeds[speed_]) : 0;
        const auto due = std::min(drives_.end(),play_from_+passed);
        if (due > position_) {
            if (ready(due)) {
                position_ = due;
                dirty_ = true;
            } else stop_ = due;
        }
    }
    if (position_ >= drives_.end()) {
        playing_ = false;
        dirty_ = true;
    }
}

// Pictures

std::optional<PictureName> ComparisonView::wanted(int side, std::size_t position) const {
    const auto* drive = drives_.drive(side);
    if (!drive) return std::nullopt;
    auto state = std::min(position,drive->tape.size());
    if (!live_) {
        const auto image = moment_at(drive->tape,runs_.steps,runs_.delay,state).image;
        if (!image) return std::nullopt;
        state = drive->tape.lockstep()->frames[*image];
    }
    // The same state gives the same picture, so make it only once.
    const auto& from = sides_[side && drives_.drive(0) && state <= drives_.shared() ? 0 : side];
    return PictureName{selected_,from.policy,*from.run,state};
}

bool ComparisonView::ready(std::size_t position) {
    for (int side : {0,1}) {
        const auto name = wanted(side,position);
        if (name && !pictures_.find(*name)) return false;
    }
    return true;
}

// Replay in slices that leave time for input and drawing.
void ComparisonView::update_states() {
    const auto limit = monotonic_us()+8000;
    for (int side : {0,1}) {
        auto& pane = panes_[side];
        if (!pane.states) continue;
        const auto total = drives_.drive(side)->tape.size();
        const auto before = pane.states->known();
        while (pane.states->known() < total && monotonic_us() < limit) pane.states->advance(64);
        // Only a long drive takes more than one update. Show how far it is.
        if (const auto after = pane.states->known(); after != before && (after == total || 20*before/total != 20*after/total)) dirty_ = true;
        const auto at = std::min(position_,total);
        if (at > pane.states->known() || car(side)) continue;
        pane.here.emplace(pane.states->at(at));
        dirty_ = true;
    }
}

void ComparisonView::update_pictures() {
    if (auto frame = views_.take(); frame && making_ && frame->epoch == making_epoch_ && frame->step == making_->state) {
        // The record has the digest of what every policy saw first.
        if (const auto& first = runs_.cases[making_->entry].first_image; !making_->state && !first.empty())
            start_matches_[making_->entry] = sha256(frame->rgb) == first;
        pictures_.add(*making_,std::move(frame->rgb));
        making_.reset();
        dirty_ = true;
    }
    std::vector<PictureName> wishes;
    auto wish = [&](const std::optional<PictureName>& name) {
        if (name && !pictures_.find(*name) && std::find(wishes.begin(),wishes.end(),*name) == wishes.end()) wishes.push_back(*name);
    };
    const auto next = stop_.value_or(position_);
    const auto after = live_ ? next+1 : (next/runs_.steps+1)*runs_.steps;
    for (const auto at : {position_,next,after})
        if (at <= drives_.end()) for (int side : {0,1}) wish(wanted(side,at));
    // Every drive starts in the same state, so one picture checks them all.
    if (const auto& first = sides_[drives_.drive(0) ? 0 : 1]; first.run && !start_matches_[selected_] && !entry().first_image.empty())
        wish(PictureName{selected_,first.policy,*first.run,0});
    if (making_ && std::find(wishes.begin(),wishes.end(),*making_) == wishes.end()) {
        views_.discard();
        making_.reset();
    }
    if (making_) return;
    for (const auto& name : wishes)
        for (int side : {0,1}) {
            const auto& states = panes_[side].states;
            if (!states || sides_[side].policy != name.policy || sides_[side].run != name.run || states->known() < name.state) continue;
            const auto world = states->at(name.state);
            const auto& image = entry().image;
            views_.request(world,View::front,image.width,image.height,0,image.rendering,image.quality,true);
            making_ = name;
            making_epoch_ = world.epoch;
            return;
        }
}

void ComparisonView::update(std::uint64_t now) {
    if (feedback_.active()) return;
    take_cases();
    if (page_ != Page::drives) return;
    play(now);
    update_states();
    update_pictures();
}

bool ComparisonView::settled() const {
    if (page_ == Page::cases) return !left_to_check_;
    if (!checked_[selected_] || playing_) return false;
    for (int side : {0,1}) {
        const auto& pane = panes_[side];
        const auto* drive = drives_.drive(side);
        if (!drive) continue;
        if (pane.states->known() < drive->tape.size() || !car(side)) return false;
        if (const auto name = wanted(side,position_); name && pane.shown != name) return false;
    }
    return true;
}

bool ComparisonView::busy() const {
    if (feedback_.active()) return false;
    return left_to_check_ || (page_ == Page::drives && (making_ || !settled()));
}

// What the page shows, without any paths.
Json ComparisonView::navigation() const {
    const bool list = page_ == Page::cases;
    Json view = {{"page",list ? "comparison-cases" : "comparison"},{"frame",position_},{"case",entry().id},
                 {"filter",filter_names[std::size_t(filter_)]},{"order",by_difference_ ? "difference" : "check"},
                 {"controlsOpen",controls_.open}};
    for (int side : {0,1}) {
        const auto policy = list ? (side ? pairs_[pair_].second : pairs_[pair_].first) : sides_[side].policy;
        view[side ? "right" : "left"] = {{"policy",runs_.policies[policy]}};
        if (!list) view[side ? "right" : "left"]["drive"] = sides_[side].run ? Json(*sides_[side].run+1) : Json();
    }
    if (!list) view.update({{"cameras",live_ ? "step" : "received"},{"details",details_},{"playing",playing_},{"speed",speeds[speed_]}});
    return view;
}

// The same with the pictures on the screen, each with its own step.
Json ComparisonView::describe() const {
    auto view = navigation();
    view["runsFnv32"] = runs_.checksum;
    if (page_ == Page::cases) return view;
    for (int side : {0,1}) {
        auto& info = view[side ? "right" : "left"];
        const auto& series = entry().series[sides_[side].policy];
        info.update({{"counts",bool(series.result())},{"outcome",series_outcome(series)},{"image",nullptr}});
        const auto& pane = panes_[side];
        if (!pane.shown) continue;
        const auto& frames = drives_.drive(side)->tape.lockstep()->frames;
        const auto& image = entry().image;
        const auto& match = start_matches_[selected_];
        info["image"] = {{"step",pane.shown->state},{"current",pane.shown == wanted(side,position_)},
                         {"received",std::binary_search(frames.begin(),frames.end(),pane.shown->state)},
                         {"width",image.width},{"height",image.height},{"jpegQuality",image.quality},
                         {"rendering",rendering_name(image.rendering)},{"rgbFnv32",recording_checksum(*pane.pixels)},
                         {"startImageMatchesRecord",match ? Json(*match) : Json()}};
    }
    const auto images = same_images(), commands = same_commands();
    view.update({{"sameImages",images ? Json(*images) : Json()},{"sameCommands",commands ? Json(*commands) : Json()}});
    return view;
}

Json ComparisonView::feedback_context(const std::filesystem::path& dir) const {
    Json context = {{"view",describe()},{"state",nullptr}};
    if (page_ == Page::cases || (!drives_.drive(0) && !drives_.drive(1))) return context;
    std::array<const Tape*,2> tapes{};
    std::array<const World*,2> worlds{};
    for (int side : {0,1}) {
        const auto* drive = drives_.drive(side);
        if (!drive) continue;
        if (!car(side)) return context; // a long drive on its first replay
        tapes[side] = &drive->tape;
        worlds[side] = car(side);
    }
    context["state"] = save_pair_state(dir,tapes,worlds,runs_.steps,runs_.delay,position_);
    return context;
}

// Input

void ComparisonView::key(SDL_Scancode code, std::uint64_t now) {
    dirty_ = true;
    if (controls_.key(code)) return;
    // A click can arrive before the first draw of the drives page.
    if (code >= pick_row && page_ != Page::cases) return;
    if (code >= pick_pair) return change_pair(std::size_t(code-pick_pair));
    if (code >= pick_filter) {
        filter_ = Filter(code-pick_filter);
        touched_ = true;
        return arrange();
    }
    if (code >= pick_row) {
        touched_ = true;
        return select(rows_[std::min(first_row_+std::size_t(code-pick_row),rows_.size()-1)]);
    }
    const bool list = page_ == Page::cases;
    switch (code) {
    case SDL_SCANCODE_F2: feedback_.open(position_,"menu"); return;
    case SDL_SCANCODE_UP: return move_selection(-1);
    case SDL_SCANCODE_DOWN: return move_selection(1);
    case SDL_SCANCODE_TAB: if (pairs_.size() > 1) change_pair(pair_+1); return;
    case SDL_SCANCODE_R: return compare_repeats();
    default: break;
    }
    if (list) {
        switch (code) {
        case SDL_SCANCODE_ESCAPE: running_ = false; return;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE: return open();
        case SDL_SCANCODE_PAGEUP: return move_selection(-visible_rows);
        case SDL_SCANCODE_PAGEDOWN: return move_selection(visible_rows);
        case SDL_SCANCODE_HOME: return move_selection(-int(rows_.size()));
        case SDL_SCANCODE_END: return move_selection(int(rows_.size()));
        case SDL_SCANCODE_O: by_difference_ = !by_difference_; return arrange();
        case SDL_SCANCODE_LEFT: case SDL_SCANCODE_RIGHT: {
            // Go to the next kind that has any cases.
            const int count = int(filter_names.size()), by = code == SDL_SCANCODE_LEFT ? count-1 : 1;
            touched_ = true;
            const auto any_matches = [&] {
                for (std::size_t i=0;i<results_.size();++i) if (passes(i)) return true;
                return false;
            };
            do filter_ = Filter((int(filter_)+by)%count);
            while (!any_matches());
            return arrange();
        }
        default: return;
        }
    }
    switch (code) {
    case SDL_SCANCODE_ESCAPE:
        page_ = Page::cases;
        playing_ = false;
        position_ = 0;
        repeats_of_.reset();
        plan_.reset();
        return;
    case SDL_SCANCODE_LEFT: return seek(position_-std::min<std::size_t>(position_,1));
    case SDL_SCANCODE_RIGHT: return seek(position_+1);
    case SDL_SCANCODE_PAGEUP: return step_image(-1);
    case SDL_SCANCODE_PAGEDOWN: return step_image(1);
    case SDL_SCANCODE_HOME: return seek(0);
    case SDL_SCANCODE_END: return seek(drives_.end());
    case SDL_SCANCODE_D: return seek(drives_.landing());
    case SDL_SCANCODE_C: if (const auto at = drives_.next_contact(position_)) seek(*at); return;
    case SDL_SCANCODE_V: live_ = !live_; return;
    case SDL_SCANCODE_I: details_ = !details_; return;
    case SDL_SCANCODE_S:
        speed_ = (speed_+1)%int(speeds.size());
        return restart_clock(now);
    case SDL_SCANCODE_SPACE:
        playing_ = !playing_ && drives_.end();
        if (playing_ && position_ == drives_.end()) position_ = 0;
        return restart_clock(now);
    default: return;
    }
}

void ComparisonView::handle(const SDL_Event& event) {
    const auto now = monotonic_us();
    const bool editing = feedback_.active();
    if (!editing) controls_.track(event);
    if (feedback_.handle(event,position_)) {
        dragging_ = false;
        if (editing && !feedback_.active()) {
            controls_.pointer = {-1,-1};
            restart_clock(now);
        }
        dirty_ = true;
        if (feedback_.saving()) draw();
        return;
    }
    const auto before = navigation();
    switch (event.type) {
    case SDL_QUIT: running_ = false; return;
    case SDL_DROPFILE: case SDL_DROPTEXT: SDL_free(event.drop.file); return;
    case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_CLOSE) running_ = false;
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) dragging_ = false;
        dirty_ = true;
        break;
    case SDL_KEYDOWN:
        if (!event.key.repeat || Controls::repeatable(event.key.keysym.scancode)) key(event.key.keysym.scancode,now);
        break;
    case SDL_MOUSEBUTTONDOWN:
        if (event.button.button != SDL_BUTTON_LEFT) break;
        dirty_ = true;
        feedback_.event(position_,"click",{{"x",event.button.x},{"y",event.button.y}});
        click({event.button.x,event.button.y},event.button.clicks,now);
        break;
    case SDL_MOUSEBUTTONUP: dragging_ = false; break;
    case SDL_MOUSEMOTION:
        dirty_ = true;
        if (dragging_) scrub(event.motion.x);
        break;
    case SDL_MOUSEWHEEL:
        if (page_ == Page::cases && event.wheel.y) key(event.wheel.y > 0 ? SDL_SCANCODE_UP : SDL_SCANCODE_DOWN,now);
        break;
    }
    if (auto after = navigation(); before != after) feedback_.event(position_,dragging_ ? "scrub" : "inspect",std::move(after));
}
}
