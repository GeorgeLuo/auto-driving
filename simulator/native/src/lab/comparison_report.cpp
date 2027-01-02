#include "lab/comparison_report.hpp"
#include "lab/clearance.hpp"
#include "lab/floor_plan.hpp"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <map>
#include <sstream>
#include <utility>

namespace sim::lab {
namespace {
constexpr std::size_t most_conditions = 4;
constexpr auto caution = "Contact and distance describe a drive. They do not say whether a route was completed.";
using Picked = std::vector<std::size_t>;

double rounded(double value) { return std::round(value*1e6)/1e6; }

std::string decimal(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << value;
    return out.str();
}

std::string join(const std::vector<std::string>& parts, const char* separator) {
    std::string text;
    for (const auto& part : parts) text += (text.empty() ? "" : separator)+part;
    return text;
}

std::string cases(std::size_t n) { return std::to_string(n)+(n == 1 ? " case" : " cases"); }

// "1.20" or "1.20 to 2.61"
std::string range(const std::vector<double>& values) {
    const auto [low,high] = std::minmax_element(values.begin(),values.end());
    const auto from = decimal(*low), to = decimal(*high);
    return from == to ? from : from+" to "+to;
}

std::string reason(const PolicyRun& run) { return run.record.value("reason",std::string("unknown reason")); }

std::optional<double> ended_at(const PolicyRun& run) {
    if (!run.measured) return std::nullopt;
    return run.measured->tape.evaluator().at("simulationTimeSeconds").get<double>();
}
}

// A result stands in for the scheduled repeats only when all of them hold.
std::string series_outcome(const Series& series) {
    switch (series.ending) {
    case Ending::missing: return series.runs.empty() ? "did not run" : "missing repeats";
    case Ending::different: return "not repeatable";
    case Ending::broken: {
        const auto& bad = *std::find_if(series.runs.begin(),series.runs.end(),[](const auto& r){return !r.problem.empty();});
        return "invalid evidence. "+bad.problem;
    }
    case Ending::failed: {
        const auto& bad = *std::find_if(series.runs.begin(),series.runs.end(),[](const auto& r){return !r.complete();});
        const auto at = ended_at(bad);
        return "failed"+(at ? " at "+decimal(*at)+" s" : "")+". "+reason(bad);
    }
    default: {
        const auto& drive = *series.result()->measured;
        const auto contact = drive.first_contact ? "hit "+decimal(*drive.first_contact)+"s" : "clear";
        return decimal(drive.tape.evaluator().at("pathLength"))+" U  "+contact;
    }
    }
}

namespace {
// A similar trajectory in a different layout needs a separate drawing.
bool same_plan(const World& a, const World& b) {
    const auto& x = a.configuration.document;
    const auto& y = b.configuration.document;
    for (const char* key : {"spawn","fps","vehicle"})
        if (x.at(key) != y.at(key)) return false;
    if (x.at("camera").at("height") != y.at("camera").at("height")) return false;
    if (a.configuration.map->raised_floor.has_value() != b.configuration.map->raised_floor.has_value()) return false;
    const auto& m = x.at("map");
    const auto& n = y.at("map");
    if (m.size()-m.count("light") != n.size()-n.count("light")) return false;
    for (const auto& [key,value] : m.items())
        if (key != "light" && (!n.contains(key) || n.at(key) != value)) return false;
    return true;
}

// The cases of one map, in the order of the check.
class MapCases {
public:
    MapCases(const PolicyRuns& runs, const Picked& indices)
        : runs_(runs), cases_(cases_at(runs,indices)), levels_(levels_of(cases_)) {}

    std::size_t size() const { return cases_.size(); }
    const PolicyCase& operator[](std::size_t i) const { return *cases_[i]; }

    template<class Test>
    Picked pick(Test&& test) const {
        Picked picked;
        for (std::size_t i=0;i<cases_.size();++i) if (test(*cases_[i])) picked.push_back(i);
        return picked;
    }

    // " in every case", or the number of cases with the levels that lead to them.
    std::string where(const Picked& picked) const {
        if (cases_.size() == 1) return "";
        if (picked.size() == cases_.size()) return " in every case";
        return " in "+std::to_string(picked.size())+" of "+cases(cases_.size())+" ("+condition(picked)+")";
    }

    std::string condition(const Picked& picked) const {
        const auto texts = levels_.describe(picked,most_conditions);
        if (texts.empty()) return "such as "+cases_[picked[0]]->id;
        return texts[0].empty() ? "all cases" : join(texts,"; ");
    }

    // Summarize only eligible starts.
    std::string completed(std::size_t policy) const {
        const auto ended = [&](Ending how) {
            return pick([&](const PolicyCase& entry) { return entry.series[policy].ending == how; });
        };
        const auto contact = ended(Ending::contact), clear = ended(Ending::clear);
        Picked both = contact;
        both.insert(both.end(),clear.begin(),clear.end());
        if (both.empty()) return "";
        const auto text = contact.empty() ? "no contact"+(clear.size() == size() ? "" : where(clear))
                        : "contact"+where(contact)+", first at "+range(values(contact,policy,&first_contact))+" s";
        return text+". Drove "+range(values(both,policy,&path_length))+" units, closest gap "+
               range(values(both,policy,&closest_gap));
    }

    // The codes that the check gave to these starts, each with its cases.
    std::vector<std::string> start_warnings() const {
        std::map<std::string,Picked> found;
        for (std::size_t i=0;i<size();++i) for (const auto& code : cases_[i]->warnings) found[code].push_back(i);
        std::vector<std::string> texts;
        for (const auto& [code,picked] : found) texts.push_back(code+where(picked));
        return texts;
    }

    // Everything that went wrong for a policy in any of its repeats, each kind
    // once with the cases, the time and a file to look at.
    struct Trouble { std::string what, why; Picked cases{}; std::vector<double> times{}; std::string file{}; };
    std::vector<Trouble> troubles(std::size_t policy) const {
        std::vector<Trouble> result;
        const auto add = [&](const std::string& what, const std::string& why, std::size_t i, std::optional<double> at,
                             const Json& file) {
            const auto same = [&](const Trouble& trouble) { return trouble.what == what && trouble.why == why; };
            auto known = std::find_if(result.begin(),result.end(),same);
            if (known == result.end()) known = result.insert(known,{what,why});
            if (known->cases.empty() || known->cases.back() != i) known->cases.push_back(i);
            if (at) known->times.push_back(*at);
            if (known->file.empty() && file.is_string()) known->file = file.get<std::string>();
        };
        for (std::size_t i=0;i<size();++i) {
            const auto& series = cases_[i]->series[policy];
            const auto& drives = series.runs;
            for (const auto& run : drives) {
                const auto log = run.record.value("log",Json()), &tape = run.record.at("tape");
                if (!run.problem.empty()) add("INVALID EVIDENCE",run.problem,i,{},tape);
                else if (!run.complete()) add("FAILED",reason(run),i,ended_at(run),log.is_string() ? log : tape);
            }
            const auto& repeat = series.repeat;
            if (repeat && !repeat->same)
                add("NOT REPEATABLE",repeat->same_commands ? "the same commands gave other images or another ending"
                                                           : "the commands differ",i,repeat->differs_at,Json());
            if (drives.size() < runs_.repeats) add("NOT RUN","the comparison stopped early",i,{},Json());
        }
        return result;
    }
    std::string describe(const Trouble& trouble) const {
        const auto when = trouble.times.empty() ? "" : " at "+range(trouble.times)+" s";
        return trouble.what+when+where(trouble.cases)+": "+trouble.why;
    }

    // Cases in which every policy did exactly the same as in another one.
    std::vector<Picked> equal_drives() const {
        std::vector<Picked> groups;
        for (std::size_t i=0;i<size();++i) {
            const auto same = [&](const Picked& group) { return equal(*cases_[group[0]],*cases_[i]); };
            const auto known = std::find_if(groups.begin(),groups.end(),same);
            if (known == groups.end()) groups.push_back({i});
            else known->push_back(i);
        }
        return groups;
    }

private:
    const PolicyRuns& runs_;
    std::vector<const PolicyCase*> cases_;
    CaseLevels levels_;

    static std::vector<const PolicyCase*> cases_at(const PolicyRuns& runs, const Picked& indices) {
        std::vector<const PolicyCase*> result;
        for (auto index : indices) result.push_back(&runs.cases[index]);
        return result;
    }
    static CaseLevels levels_of(const std::vector<const PolicyCase*>& entries) {
        std::vector<Levels> levels;
        for (const auto* entry : entries) levels.push_back(entry->levels);
        return CaseLevels(levels);
    }

    static double first_contact(const MeasuredDrive& drive) { return *drive.first_contact; }
    static double path_length(const MeasuredDrive& drive) { return drive.tape.evaluator().at("pathLength"); }
    static double closest_gap(const MeasuredDrive& drive) { return drive.closest_gap; }
    std::vector<double> values(const Picked& picked, std::size_t policy, double (*value)(const MeasuredDrive&)) const {
        std::vector<double> result;
        for (auto i : picked) result.push_back(value(*cases_[i]->series[policy].result()->measured));
        return result;
    }

    bool equal(const PolicyCase& a, const PolicyCase& b) const {
        for (std::size_t policy=0;policy<runs_.policies.size();++policy) {
            const auto *x = a.series[policy].result(), *y = b.series[policy].result();
            if (!x || !y || x->measured->closest_gap != y->measured->closest_gap) return false;
            const auto &p = x->measured->path, &q = y->measured->path;
            const auto same_place = [](Vec u, Vec v) { return u.x == v.x && u.z == v.z; };
            if (x->measured->contacts != y->measured->contacts ||
                !std::equal(p.begin(),p.end(),q.begin(),q.end(),same_place)) return false;
        }
        return same_plan(*a.start,*b.start);
    }
};

std::vector<std::pair<std::string,Picked>> by_map(const PolicyRuns& runs) {
    std::vector<std::pair<std::string,Picked>> maps;
    std::map<std::string,std::size_t> known;
    for (std::size_t i=0;i<runs.cases.size();++i) {
        const auto [entry,added] = known.emplace(runs.cases[i].map,maps.size());
        if (added) maps.push_back({runs.cases[i].map,{}});
        maps[entry->second].second.push_back(i);
    }
    return maps;
}

// Contact with one policy but not with the other, which changes the outcome.
std::vector<std::string> changes(const PolicyRuns& runs, const MapCases& map, std::size_t first, std::size_t second) {
    std::vector<std::string> lines;
    for (const auto& [with,without] : {std::pair{first,second},std::pair{second,first}}) {
        const auto picked = map.pick([&,with=with,without=without](const PolicyCase& entry) {
            return entry.series[with].ending == Ending::contact && entry.series[without].ending == Ending::clear;
        });
        if (!picked.empty())
            lines.push_back("with "+runs.policies[with]+" but not with "+runs.policies[without]+map.where(picked));
    }
    return lines;
}

Json measured_json(const PolicyRun& run) {
    Json result = {{"repeat",run.record.at("repeat")},{"status",run.record.at("status")},{"tape",run.record.at("tape")},
                   {"decisions",run.record.at("decisions")},{"log",run.record.value("log",Json())},
                   {"evidence",!run.problem.empty() ? "invalid" : run.measured ? "verified" : "none"}};
    if (!run.complete()) result.update({{"stage",run.record.value("stage",Json())},{"reason",reason(run)}});
    if (!run.problem.empty()) result["problem"] = run.problem;
    if (!run.measured) return result;
    const auto& drive = *run.measured;
    const auto measures = drive.tape.evaluator();
    const Vec from = drive.path.front(), to = drive.path.back();
    for (const char* key : {"contactLimitedSteps","pathLength","simulationTimeSeconds","finalPose","trace32"})
        result[key] = measures.at(key);
    const Json gap = {{"units",rounded(drive.closest_gap)},{"simulationTimeSeconds",rounded(drive.closest_seconds)}};
    result.update({{"steps",drive.tape.size()},{"contacts",drive.contacts.size()},{"closestGap",gap},
                   {"firstContactSeconds",drive.first_contact ? Json(rounded(*drive.first_contact)) : Json()},
                   {"displacement",rounded(std::hypot(to.x-from.x,to.z-from.z))}});
    return result;
}

Json repeat_json(const Series& series, std::size_t planned) {
    const auto& repeat = series.repeat;
    if (!repeat || (repeat->same && series.runs.size() != planned)) return {{"result",planned == 1 ? "not repeated" : "unknown"}};
    if (repeat->same) return {{"result","identical"}};
    const auto at = repeat->differs_at ? Json(rounded(*repeat->differs_at)) : Json();
    return {{"result","different"},{"firstDifferenceSeconds",at},{"cause",repeat->same_commands ? "image or ending" : "policy"}};
}

Json pair_json(const std::optional<PairedDrives>& pair) {
    if (!pair) return nullptr;
    const auto& gap = pair->gap;
    return {{"comparedSteps",pair->steps},{"firstDifferenceSeconds",pair->differs_at ? Json(rounded(*pair->differs_at)) : Json()},
            {"separation",{{"final",rounded(gap.current)},{"max",rounded(gap.peak)},{"rms",rounded(gap.rms())}}}};
}

struct Totals { std::size_t planned = 0, kept = 0, failed = 0, invalid = 0, different = 0, unknown = 0; };
Totals totals(const PolicyRuns& runs) {
    Totals result;
    result.planned = runs.cases.size()*runs.policies.size()*runs.repeats;
    for (const auto& entry : runs.cases)
        for (const auto& series : entry.series) {
            const auto& drives = series.runs;
            result.kept += drives.size();
            for (const auto& run : drives) {
                result.failed += !run.complete();
                result.invalid += !run.problem.empty();
            }
            if (runs.repeats == 1) continue;
            const auto& repeat = series.repeat;
            if (!repeat || drives.size() != runs.repeats) ++result.unknown;
            else if (!repeat->same) ++result.different;
        }
    return result;
}

// How each policy fared, counting a start at most once.
std::map<Ending,std::size_t> endings(const PolicyRuns& runs, std::size_t policy) {
    std::map<Ending,std::size_t> result;
    for (const auto& entry : runs.cases) ++result[entry.series[policy].ending];
    return result;
}

// Contact with the baseline against contact with another policy, from the
// starts where both of them completed.
struct Contacts { std::size_t both = 0, only_baseline = 0, only_other = 0, neither = 0, incomparable = 0; };
Contacts paired_contacts(const PolicyRuns& runs, std::size_t other) {
    Contacts result;
    for (const auto& entry : runs.cases) {
        const auto a = entry.series[0].ending, b = entry.series[other].ending;
        const auto finished = [](Ending e) { return e == Ending::contact || e == Ending::clear; };
        if (!finished(a) || !finished(b)) ++result.incomparable;
        else if (a == Ending::contact) ++(b == Ending::contact ? result.both : result.only_baseline);
        else ++(b == Ending::contact ? result.only_other : result.neither);
    }
    return result;
}

std::string outcome_counts(const PolicyRuns& runs, std::size_t policy) {
    // A drive that failed never counts as one without contact.
    auto ended = endings(runs,policy);
    const auto completed = ended[Ending::contact]+ended[Ending::clear];
    std::string text = !completed ? "no eligible drives" : "contact in "+std::to_string(ended[Ending::contact])+" of "+
                       std::to_string(completed)+(completed == 1 ? " drive" : " drives");
    for (const auto& [how,word] : {std::pair{Ending::failed," failed"},std::pair{Ending::broken," without valid evidence"},
                                   std::pair{Ending::missing," incomplete"},{Ending::different," not repeatable"}})
        if (ended[how]) text += ", "+std::to_string(ended[how])+word;
    return text;
}

// How much of the comparison took place, and whether it can be relied on.
std::string headline(const PolicyRuns& runs, const Totals& sum) {
    auto text = std::to_string(sum.kept);
    if (sum.kept != sum.planned) text = "PARTIAL: "+text+" of "+std::to_string(sum.planned);
    text += " drives, "+(sum.failed ? std::to_string(sum.failed) : std::string("none"))+" failed. ";
    if (runs.repeats == 1) return text+"Repeats were not checked";
    if (sum.different)
        return text+"Repeats differ for "+std::to_string(sum.different)+" of "+
               std::to_string(runs.cases.size()*runs.policies.size())+" starts and policies";
    return text+(sum.unknown || sum.failed || sum.invalid ? "Some repeats could not be checked" : "All repeats are identical");
}

std::vector<std::string> pair_text(const PolicyRuns& runs, const MapCases& map, std::size_t other, const std::string& directory) {
    std::vector<std::string> lines;
    for (const auto& change : changes(runs,map,0,other)) lines.push_back("contact "+change);
    std::vector<double> times;
    std::size_t same = 0, widest = 0;
    double gap = -1;
    for (std::size_t i=0;i<map.size();++i) {
        const auto pair = pair_drives(map[i].series[0],map[i].series[other]);
        if (!pair) continue;
        if (pair->differs_at) {
            times.push_back(*pair->differs_at);
            if (pair->gap.peak > gap) { gap = pair->gap.peak; widest = i; }
        } else ++same;
    }
    const auto names = runs.policies[0]+" and "+runs.policies[other];
    if (same) lines.push_back(names+" gave the same commands in "+cases(same));
    if (times.empty()) return lines;
    lines.push_back(names+" first differ at "+range(times)+" s and get up to "+decimal(gap)+" units apart");
    for (auto policy : {std::size_t(0),other})
        lines.push_back("  "+directory+"/"+map[widest].series[policy].result()->record.at("tape").get<std::string>());
    return lines;
}
}

std::string comparison_headline(const PolicyRuns& runs) { return headline(runs,totals(runs)); }

std::vector<std::string> contact_changes(const PolicyRuns& runs, const std::string& map, std::size_t first, std::size_t second) {
    Picked indices;
    for (std::size_t i=0;i<runs.cases.size();++i) if (runs.cases[i].map == map) indices.push_back(i);
    return changes(runs,MapCases(runs,indices),first,second);
}

bool comparison_holds(const PolicyRuns& runs) {
    const auto sum = totals(runs);
    return runs.record.at("complete") == true && sum.kept == sum.planned && !sum.failed && !sum.invalid &&
           !sum.different && !sum.unknown;
}

Json comparison_document(const PolicyRuns& runs) {
    Json entries = Json::array(), equal = Json::array(), outcomes = Json::object(), contacts = Json::object();
    for (std::size_t policy=0;policy<runs.policies.size();++policy) {
        auto ended = endings(runs,policy);
        outcomes[runs.policies[policy]] = {{"contact",ended[Ending::contact]},{"noContact",ended[Ending::clear]},
                                           {"failed",ended[Ending::failed]},{"invalidEvidence",ended[Ending::broken]},
                                           {"incomplete",ended[Ending::missing]},{"notRepeatable",ended[Ending::different]}};
        if (!policy) continue;
        const auto pair = paired_contacts(runs,policy);
        contacts[runs.policies[policy]] = {{"both",pair.both},{"onlyBaseline",pair.only_baseline},{"onlyThis",pair.only_other},
                                           {"neither",pair.neither},{"notComparable",pair.incomparable}};
    }
    for (const auto& entry : runs.cases) {
        Json drives = Json::object(), repeats = Json::object(), pairs = Json::object();
        for (std::size_t policy=0;policy<runs.policies.size();++policy) {
            const auto& name = runs.policies[policy];
            drives[name] = Json::array();
            for (const auto& run : entry.series[policy].runs) drives[name].push_back(measured_json(run));
            repeats[name] = repeat_json(entry.series[policy],runs.repeats);
            if (policy) pairs[name] = pair_json(pair_drives(entry.series[0],entry.series[policy]));
        }
        entries.push_back({{"id",entry.id},{"map",entry.map},{"levels",entry.levels},{"startWarnings",entry.warnings},
                           {"firstImageSha256",entry.first_image.empty() ? Json() : Json(entry.first_image)},
                           {"drives",drives},{"repeats",repeats},{"pairedWithBaseline",pairs}});
    }
    for (const auto& [name,indices] : by_map(runs)) {
        const MapCases map(runs,indices);
        for (const auto& group : map.equal_drives()) {
            if (group.size() == 1) continue;
            auto& ids = equal.emplace_back();
            for (auto i : group) ids.push_back(map[i].id);
        }
    }
    const auto sum = totals(runs);
    const auto& record = runs.record;
    auto check = record.at("check");
    check.erase("selected");
    return {{"schemaVersion",1},{"kind","policy-comparison"},{"classification","non-sensor"},
            {"complete",record.at("complete")},{"runsFnv32",runs.checksum},{"meaning",caution},{"check",check},{"schedule",record.at("schedule")},
            {"policies",record.at("policies")},{"baseline",runs.policies[0]},
            {"drives",{{"planned",sum.planned},{"kept",sum.kept},{"failed",sum.failed},{"invalidEvidence",sum.invalid},
                       {"differentRepeats",sum.different}}},
            {"outcomes",outcomes},{"contactWithBaseline",contacts},{"equalDrives",equal},{"cases",entries}};
}

std::vector<std::string> comparison_text(const PolicyRuns& runs, const std::string& directory) {
    const auto sum = totals(runs);
    const auto unusable = runs.record.at("check").at("unusable").size();
    std::vector<std::string> lines{headline(runs,sum)};
    if (unusable)
        lines.push_back(cases(unusable)+" of the check could not be used and "+(unusable == 1 ? "was" : "were")+" not driven");
    std::size_t wide = 0;
    for (const auto& name : runs.policies) wide = std::max(wide,name.size());
    for (std::size_t policy=0;policy<runs.policies.size();++policy) {
        const auto& who = runs.policies[policy];
        auto line = "  "+who+std::string(wide-who.size()+2,' ')+outcome_counts(runs,policy);
        if (policy) {
            const auto pair = paired_contacts(runs,policy);
            const auto starts = runs.cases.size()-pair.incomparable;
            if (starts)
                line += ". Contact only with "+runs.policies[0]+" from "+std::to_string(pair.only_baseline)+", only with "+
                        who+" from "+std::to_string(pair.only_other)+" of "+std::to_string(starts)+
                        (starts == 1 ? " common start" : " common starts");
        }
        lines.push_back(line);
    }
    for (const auto& [name,indices] : by_map(runs)) {
        const MapCases map(runs,indices);
        lines.push_back("");
        lines.push_back(name+", "+cases(map.size()));
        if (const auto found = map.start_warnings(); !found.empty())
            lines.push_back("  the check warned about the start: "+join(found,"; "));
        for (std::size_t policy=0;policy<runs.policies.size();++policy) {
            const auto& who = runs.policies[policy];
            const std::string indent(wide+4,' ');
            std::vector<std::string> found;
            if (const auto text = map.completed(policy); !text.empty()) found.push_back(text);
            for (const auto& trouble : map.troubles(policy)) {
                found.push_back(map.describe(trouble));
                if (!trouble.file.empty()) found.push_back("  "+directory+"/"+trouble.file);
            }
            for (std::size_t i=0;i<found.size();++i)
                lines.push_back((i ? indent : "  "+who+std::string(wide-who.size()+2,' '))+found[i]);
        }
        for (std::size_t other=1;other<runs.policies.size();++other)
            for (const auto& line : pair_text(runs,map,other,directory)) lines.push_back("  "+line);
    }
    lines.push_back("");
    if (sum.invalid) lines.push_back(std::to_string(sum.invalid)+(sum.invalid == 1 ? " drive has" : " drives have")+" no valid evidence.");
    else if (sum.kept == sum.planned && !sum.failed)
        lines.push_back("Every tape replayed exactly. First image digests agree within each case.");
    lines.push_back(caution);
    return lines;
}

namespace {
// One scale for all cases of a map, so that its pictures can be compared.
PlanView common_view(const PolicyRuns& runs, const Picked& indices) {
    std::vector<const std::vector<Vec>*> paths;
    double length = 0;
    for (auto index : indices)
        for (const auto& series : runs.cases[index].series)
            if (const auto* run = series.result()) {
                paths.push_back(&run->measured->path);
                length = std::max(length,2*body_half_length*body_scale(*runs.cases[index].start));
            }
    return paths.empty() ? PlanView{} : plan_view(paths,length,overview_picture);
}

// Draw only comparable drives and say why others were omitted.
OverviewTile drive_tile(const PolicyRuns& runs, const PolicyCase& entry, PlanView view) {
    OverviewTile tile;
    std::vector<PlanDrive> drives;
    for (std::size_t policy=0;policy<runs.policies.size();++policy) {
        const auto& series = entry.series[policy];
        const auto tone = policy_tones[policy];
        tile.notes.push_back({tone,runs.policies[policy],series_outcome(series)});
        if (const auto* run = series.result())
            drives.push_back({tone,run->measured->path,run->measured->contacts,run->measured->end});
    }
    if (!drives.empty())
        tile.picture = [start=entry.start,drives=std::move(drives),view] {
            return draw_floor_plan(*start,drives,view,overview_picture);
        };
    return tile;
}

std::string schedule_text(const PolicyRuns& runs) {
    const auto delay = runs.record.at("schedule").at("delay").get<std::size_t>();
    return std::to_string(runs.decisions)+" decisions of "+std::to_string(runs.steps)+" steps"+
           (delay ? ", delay "+std::to_string(delay)+" steps" : "")+". "+
           (runs.repeats == 1 ? "One drive per policy. " : std::to_string(runs.repeats)+" repeats. ")+
           "Distance in map units (U). Red dots mark contact. ";
}
}

Overview comparison_overview(const PolicyRuns& runs) {
    Overview overview{"Policy comparison    /    Evaluator",schedule_text(runs)};
    constexpr auto limit = "Route completion is not assessed.";
    for (std::size_t policy=0;policy<runs.policies.size();++policy)
        overview.legend.push_back({policy_tones[policy],runs.policies[policy],
                                   (policy ? "thin line, " : "wide line, ")+outcome_counts(runs,policy)});
    const auto maps = by_map(runs);
    if (maps.size() == runs.cases.size()) {
        overview.subtitle += limit;
        OverviewSection all;
        for (const auto& [name,indices] : maps) {
            const auto& entry = runs.cases[indices[0]];
            auto tile = drive_tile(runs,entry,common_view(runs,indices));
            tile.title = name;
            if (!entry.warnings.empty()) tile.mark = "Start warning";
            for (const auto& [factor,level] : entry.levels) tile.caption += (tile.caption.empty() ? "" : ", ")+factor+"="+level;
            all.tiles.push_back(std::move(tile));
        }
        overview.sections.push_back(std::move(all));
        return overview;
    }
    overview.subtitle += std::string("Equal drives share a plan. ")+limit;
    for (const auto& [name,indices] : maps) {
        const MapCases map(runs,indices);
        OverviewSection section{name,cases(map.size())};
        if (const auto found = map.start_warnings(); !found.empty())
            section.notes.push_back({tones::gold,"Warning","from the check of the start: "+join(found,"; ")});
        for (std::size_t policy=0;policy<runs.policies.size();++policy) {
            const auto note = [&](const std::string& text) {
                section.notes.push_back({policy_tones[policy],runs.policies[policy],text});
            };
            for (const auto& trouble : map.troubles(policy)) note(map.describe(trouble));
        }
        for (std::size_t other=1;other<runs.policies.size();++other)
            for (const auto& change : changes(runs,map,0,other)) section.notes.push_back({tones::light,"Contact",change});
        // Thousands of distinct policy exceptions cannot fit on a single page.
        if (section.notes.size() > 10) {
            section.notes.resize(9);
            section.notes.push_back({tones::gold,"More","See report.json for all outcomes"});
        }
        const auto view = common_view(runs,indices);
        for (const auto& group : map.equal_drives()) {
            auto tile = drive_tile(runs,map[group[0]],view);
            if (map.size() > 1) tile.caption = map.condition(group);
            section.tiles.push_back(std::move(tile));
        }
        overview.sections.push_back(std::move(section));
    }
    return overview;
}
}
