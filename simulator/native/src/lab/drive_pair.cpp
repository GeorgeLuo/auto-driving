#include "lab/drive_pair.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <numeric>
#include <sstream>

namespace sim::lab {
namespace {
std::string decimal(double value, int digits) {
    std::ostringstream out;
    // Two very small inputs can agree even after 17 decimal places.
    if (digits < 17) out << std::fixed;
    out << std::setprecision(digits) << value;
    return out.str();
}
}

Moment moment_at(const Tape& tape, std::size_t steps, std::size_t delay, std::size_t state) {
    Moment moment;
    const auto at = moment.state = std::min(state,tape.size());
    const auto& frames = tape.lockstep()->frames;
    const auto later = std::upper_bound(frames.begin(),frames.end(),at);
    if (later != frames.begin()) moment.image = std::size_t(later-frames.begin())-1;
    if (at) moment.previous = tape.input_at(at-1);
    if (at == tape.size()) return moment;
    moment.command = tape.input_at(at);
    // Every image leads to one action, which takes over after the delay.
    const auto decision = at/steps;
    if (at%steps >= delay) moment.source = decision;
    else if (decision) moment.source = decision-1;
    return moment;
}

std::string steering_text(double left, int digits) {
    const auto size = decimal(std::abs(left),digits);
    const bool straight = size.find_first_not_of("0.") == std::string::npos;
    return (straight ? "" : left > 0 ? "L " : "R ")+size;
}

std::string command_text(const Input& input, int digits) {
    return steering_text(input.steering,digits)+"  "+decimal(input.throttle,digits)+
           (input.forward ? " fwd" : input.reverse ? " rev" : " none");
}

int telling_digits(const Input& a, const Input& b) {
    int digits = 2;
    if (!same_command(a,b)) while (digits < 17 && command_text(a,digits) == command_text(b,digits)) ++digits;
    return digits;
}

DrivePair::DrivePair(const MeasuredDrive* left, const MeasuredDrive* right) : drives_{left,right} {
    for (const auto* drive : drives_) if (drive) end_ = std::max(end_,drive->tape.size());
    if (!left || !right) return;
    differs_ = first_difference(left->tape,right->tape);
    shared_ = differs_.value_or(std::min(left->tape.size(),right->tape.size()));
}

std::size_t DrivePair::landing() const {
    if (differs_) return *differs_;
    // Without another command the next best thing is where one of them stops.
    return drives_[0] && drives_[1] && shared_ < end_ ? shared_ : 0;
}

std::optional<double> DrivePair::apart(std::size_t state) const {
    if (!drives_[0] || !drives_[1] || state >= drives_[0]->path.size() || state >= drives_[1]->path.size()) return std::nullopt;
    const Vec a = drives_[0]->path[state], b = drives_[1]->path[state];
    return std::hypot(a.x-b.x,a.z-b.z);
}

std::optional<std::size_t> DrivePair::next_contact(std::size_t state) const {
    std::optional<std::size_t> next, first;
    for (const auto* drive : drives_) {
        if (!drive || drive->contacts.empty()) continue;
        const auto& contacts = drive->contacts;
        if (!first || contacts.front() < *first) first = contacts.front();
        const auto after = std::upper_bound(contacts.begin(),contacts.end(),state);
        if (after != contacts.end() && (!next || *after < *next)) next = *after;
    }
    return next ? next : first;
}

bool DrivePair::contact_begins(int side, std::size_t state) const {
    return drives_[side] && std::binary_search(drives_[side]->contacts.begin(),drives_[side]->contacts.end(),state);
}

std::optional<std::size_t> shown_run(const Series& series) {
    for (std::size_t i=0;i<series.runs.size();++i) if (series.runs[i].measured) return i;
    return std::nullopt;
}

std::optional<std::size_t> different_run(const Series& series) {
    const auto first = shown_run(series);
    if (!first) return std::nullopt;
    const auto& a = series.runs[*first];
    for (auto i=*first+1;i<series.runs.size();++i) {
        const auto& b = series.runs[i];
        if (!b.measured) continue;
        const auto& x = a.measured->tape;
        const auto& y = b.measured->tape;
        if (first_difference(x,y) || x.size() != y.size() || a.record.value("digest",Json()) != b.record.value("digest",Json())) return i;
    }
    return std::nullopt;
}

PairResult contrast(const PolicyCase& entry, std::size_t first, std::size_t second) {
    const auto pair = pair_drives(entry.series.at(first),entry.series.at(second));
    if (!pair) return {};
    const auto kind = entry.series[first].ending != entry.series[second].ending ? Contrast::contact :
                      pair->differs_at ? Contrast::commands : Contrast::same;
    return {kind,pair->differs_at,pair->gap.peak};
}

std::vector<std::size_t> most_different(const std::vector<PairResult>& results) {
    // Cases that cannot be compared need attention before those without any difference.
    const auto rank = [](Contrast kind) {
        return kind == Contrast::contact ? 0 : kind == Contrast::commands ? 1 : kind == Contrast::excluded ? 2 : 3;
    };
    std::vector<std::size_t> order(results.size());
    std::iota(order.begin(),order.end(),std::size_t(0));
    std::stable_sort(order.begin(),order.end(),[&](std::size_t a, std::size_t b) {
        const int x = rank(results[a].kind), y = rank(results[b].kind);
        return x != y ? x < y : results[a].apart > results[b].apart;
    });
    return order;
}
}
