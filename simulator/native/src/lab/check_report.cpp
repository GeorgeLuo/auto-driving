#include "lab/check_report.hpp"
#include <algorithm>
#include <map>
#include <utility>

namespace sim::lab {
namespace {
constexpr std::size_t most_notes = 12, most_conditions = 4;

std::string join(const std::vector<std::string>& parts, const char* separator) {
    std::string text;
    for (const auto& part : parts) text += (text.empty() ? "" : separator)+part;
    return text;
}

// The plan that was checked, in the format of a plan. Reports may be shared,
// so they never show the directory of a map.
Json describe(const Plan& plan) {
    Json result = {{"version",1},{"maps",Json::object()},{"factors",Json::object()},{"common",Json::object()}};
    for (const auto& map : plan.maps) result["maps"][map.name] = map.file.filename().string();
    for (const auto& common : plan.common) result["common"].merge_patch(common.settings);
    for (const auto& factor : plan.factors)
        for (const auto& level : factor.levels) result["factors"][factor.name][level.name] = level.settings;
    return result;
}

std::vector<OverviewNote> labelled(const std::vector<CheckNote>& notes) {
    std::vector<OverviewNote> result;
    for (const auto& note : notes)
        result.push_back({note.failed ? tones::coral : tones::gold,note.failed ? "Error" : "Warning",note.text});
    return result;
}

std::function<DecodedImage()> picture(const CheckResult& result) {
    if (result.image.empty()) return {};
    return [jpeg=result.image] { return read_jpeg(jpeg); };
}

OverviewTile marked_tile(const CheckResult& result, const std::string& caption) {
    OverviewTile tile{"",caption,{},picture(result)};
    for (const auto& problem : result.report.at("problems"))
        if (const auto code = problem.at("code").get<std::string>(); code == "dark" || code == "bright" || code == "flat")
            tile.mark = code;
    return tile;
}

// Keep the last factor that changes the picture in steady columns.
int steady_columns(const Plan& plan, const std::vector<OverviewTile>& tiles) {
    constexpr int most = OverviewSection::most_columns;
    for (auto factor=plan.factors.rbegin();factor!=plan.factors.rend();++factor) {
        const auto key = " "+factor->name+"=";
        const auto names_it = [&](const OverviewTile& tile) { return (" "+tile.caption).find(key) != std::string::npos; };
        if (std::none_of(tiles.begin(),tiles.end(),names_it)) continue;
        const int levels = int(factor->levels.size());
        return levels > most ? most : most-most%levels;
    }
    return most;
}
}

std::size_t CheckGroup::count(const char* status) const {
    return std::size_t(std::count_if(results.begin(),results.end(),
                                     [&](const auto* result) { return result->report.at("status") == status; }));
}

std::string CheckGroup::summary() const {
    std::vector<std::string> parts;
    const std::pair<const char*,const char*> words[] = {{"ok"," ok"},{"warning"," with warnings"},{"error"," with errors"}};
    for (const auto& [status,text] : words)
        if (const auto n = count(status)) parts.push_back(std::to_string(n)+text);
    return join(parts,", ");
}

std::vector<std::vector<std::size_t>> CheckGroup::pictures() const {
    std::map<std::vector<unsigned char>,std::size_t> known;
    std::vector<std::vector<std::size_t>> groups;
    for (std::size_t i=0;i<results.size();++i) {
        if (results[i]->image.empty()) continue;
        const auto [group,added] = known.emplace(results[i]->image,groups.size());
        if (added) groups.emplace_back();
        groups[group->second].push_back(i);
    }
    return groups;
}

std::vector<std::string> CheckGroup::conditions(const std::vector<std::vector<std::size_t>>& cases) const {
    std::vector<Levels> levels;
    for (const auto* result : results) levels.push_back(result->entry.levels);
    const CaseLevels all(levels);
    std::vector<std::string> texts;
    for (const auto& picked : cases) {
        const auto described = all.describe(picked,most_conditions);
        if (described.empty())
            texts.push_back(std::to_string(picked.size())+" cases, such as "+results[picked.front()]->entry.id);
        else texts.push_back(described[0].empty() ? "all cases" : join(described,"; "));
    }
    return texts;
}

std::vector<CheckNote> CheckGroup::notes() const {
    std::map<std::string,std::size_t> known;
    std::vector<CheckNote> notes;
    std::vector<std::vector<std::size_t>> cases;
    for (const char* severity : {"error","warning"})
        for (std::size_t i=0;i<results.size();++i)
            for (const auto& problem : results[i]->report.at("problems")) {
                if (problem.at("severity") != severity) continue;
                const auto [note,added] = known.emplace(problem.at("message").get<std::string>(),notes.size());
                if (added) {
                    notes.push_back({problem.at("severity") == "error",note->first});
                    cases.emplace_back();
                }
                cases[note->second].push_back(i);
            }
    const auto more = notes.size() > most_notes ? notes.size()-most_notes : 0;
    notes.resize(notes.size()-more);
    cases.resize(notes.size());
    if (results.size() > 1) {
        const auto where = conditions(cases);
        for (std::size_t i=0;i<notes.size();++i) notes[i].text = where[i]+": "+notes[i].text;
    }
    if (more) notes.push_back({false,"and "+std::to_string(more)+" other kinds of problems in some cases"});
    return notes;
}

std::vector<CheckGroup> group_by_map(const Plan& plan, const std::vector<CheckResult>& results) {
    std::vector<CheckGroup> maps;
    std::map<std::size_t,std::size_t> known;
    for (const auto& result : results) {
        const auto [group,added] = known.emplace(result.entry.map,maps.size());
        if (added) maps.push_back({plan.maps[result.entry.map].name});
        maps[group->second].results.push_back(&result);
    }
    return maps;
}

Json check_document(const Plan& plan, const std::string& design, const std::vector<CheckResult>& results) {
    Json maps = Json::object(), cases = Json::array(), same = Json::array();
    for (const auto& map : group_by_map(plan,results))
        maps[map.name] = {{"cases",map.results.size()},{"ok",map.count("ok")},{"warning",map.count("warning")},
                          {"error",map.count("error")}};
    CheckGroup all{""};
    for (const auto& result : results) {
        cases.push_back(result.report);
        all.results.push_back(&result);
    }
    for (const auto& picture : all.pictures()) {
        if (picture.size() == 1) continue;
        auto& names = same.emplace_back();
        for (auto index : picture) names.push_back(results[index].entry.id);
    }
    return {{"schemaVersion",1},{"kind","check"},{"classification","non-sensor"},
            {"checked",{"map loading","fit at spawn and at the start of a tour","first front camera image, taken twice",
                        "full throttle straight ahead and back for up to one car length"}},
            {"notChecked",{"routes","other poses","steering","controllers"}},
            {"design",design},{"plan",describe(plan)},{"maps",maps},{"identicalFirstImages",same},{"cases",cases}};
}

Overview check_overview(const Plan& plan, const std::vector<CheckGroup>& maps) {
    Overview overview{"First front camera images","Starts were checked, routes were not."};
    auto& sections = overview.sections;
    if (std::all_of(maps.begin(),maps.end(),[](const CheckGroup& map) { return map.results.size() == 1; })) {
        sections.push_back({"",""});
        for (const auto& map : maps) {
            const auto& entry = map.results[0]->entry;
            std::vector<std::string> levels;
            for (const auto& [factor,level] : entry.levels) levels.push_back(factor+"="+level);
            sections[0].tiles.push_back({map.name,join(levels,", "),labelled(map.notes()),picture(*map.results[0])});
        }
        return overview;
    }
    overview.subtitle += " Equal images of one map appear once.";
    for (const auto& map : maps) {
        OverviewSection section{map.name,map.summary(),labelled(map.notes())};
        const auto pictures = map.pictures();
        const auto captions = map.conditions(pictures);
        for (std::size_t i=0;i<pictures.size();++i)
            section.tiles.push_back(marked_tile(*map.results[pictures[i][0]],captions[i]));
        section.columns = steady_columns(plan,section.tiles);
        sections.push_back(std::move(section));
    }
    return overview;
}
}
