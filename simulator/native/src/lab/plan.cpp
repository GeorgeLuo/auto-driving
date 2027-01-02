#include "lab/plan.hpp"
#include "lab/files.hpp"
#include "lab/lockstep.hpp"
#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t max_id = 200;      // leaves room for an extension in a file name
constexpr std::size_t max_levels = 1000; // each is compared with all others
constexpr std::size_t max_names = 4000, max_events = 50000;

// Names become part of file names and command lines on any system, including
// file systems that ignore case.
void check_name(const std::string& kind, const std::string& name, std::string_view extra = "") {
    auto plain = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };
    auto allowed = [&](char c) { return plain(c) || c == '.' || c == '-' || c == '+' || extra.find(c) != extra.npos; };
    if (name.empty() || !std::all_of(name.begin(),name.end(),allowed) || (kind == "Map" && !plain(name[0])))
        throw std::invalid_argument(kind+" name \""+name+"\" can have only letters, digits and _ . - +"+
            (kind == "Map" ? ", starting with a letter, digit or _. A plan can give the file another name" : ""));
}

std::string folded(std::string name) {
    for (char& c : name) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return name;
}

// The first field that both changes would set, or nothing. Objects merge
// field by field. Any other value replaces whatever was there.
std::string shared_field(const Json& a, const Json& b, const std::string& path = "") {
    if (!a.is_object() || !b.is_object()) return path;
    // One of them takes an object out of the map that the other changes.
    const auto removes = [](const Json& edit) {
        const auto flag = edit.find("remove");
        return flag != edit.end() && *flag == true;
    };
    if (removes(a) || removes(b)) return path;
    for (const auto& [key,value] : a.items()) {
        if (!b.contains(key)) continue;
        // Scenario fields read as they do in a patch.
        const bool nested = !path.empty() && path != "patch";
        auto field = shared_field(value,b.at(key),nested ? path+"."+key : key);
        if (!field.empty()) return field;
    }
    return {};
}

bool changes_nothing(const Json& settings) {
    return settings.value("patch",Json::object()).empty() && settings.value("image",Json::object()).empty();
}

ImageRequest camera(const Json& settings) {
    return image_request(settings.value("image",Json::object()),LockstepOptions{}.image);
}

void check_settings(const std::string& source, const Json& settings) {
    try {
        if (!settings.is_object()) throw std::invalid_argument("Expected an object with patch or image");
        for (const auto& [key,value] : settings.items())
            if (key != "patch" && key != "image")
                throw std::invalid_argument("Unknown field: "+key+". Put map fields in patch and camera options in image");
        varied_scene(Json::object(),settings.value("patch",Json::object()));
        const auto image = settings.value("image",Json::object());
        require_keys(image,{"width","height","quality","rendering"});
        for (const char* key : {"width","height"})
            if (image.contains(key) && !image.at(key).is_number_integer())
                throw std::invalid_argument(std::string("Expected an integer for image.")+key);
        camera(settings);
    } catch (const std::exception& error) {
        throw std::invalid_argument(source+": "+error.what());
    }
}

void check_maps(const std::vector<Plan::Map>& maps) {
    if (maps.empty()) throw std::invalid_argument("Name at least one map");
    std::map<std::string,std::string> names, files;
    for (const auto& map : maps) {
        check_name("Map",map.name,",=");
        if (!names.try_emplace(folded(map.name),map.name).second)
            throw std::invalid_argument("Two maps are called "+map.name+". A plan can give them different names");
        const auto path = fs::absolute(map.file);
        std::error_code unreadable;
        const auto file = fs::weakly_canonical(path,unreadable);
        const auto [other,added] = files.try_emplace((unreadable ? path : file).string(),map.name);
        if (!added) throw std::invalid_argument(other->second+" and "+map.name+" are the same map file");
    }
}

// Validate the whole plan before any case runs.
void check(const Plan& plan) {
    check_maps(plan.maps);
    struct Source { std::string name; const Json* settings; std::size_t group; };
    std::vector<Source> sources;
    std::size_t group = 0;
    for (const auto& common : plan.common) sources.push_back({common.name,&common.settings,group++});
    std::set<std::string> names;
    for (const auto& factor : plan.factors) {
        check_name("Factor",factor.name);
        if (!names.insert(folded(factor.name)).second)
            throw std::invalid_argument("Two factors are called "+factor.name);
        if (factor.levels.empty()) throw std::invalid_argument("Factor "+factor.name+" has no levels");
        std::set<std::string> levels;
        for (const auto& level : factor.levels) {
            check_name("Level",level.name);
            if (!levels.insert(folded(level.name)).second)
                throw std::invalid_argument("Two levels of "+factor.name+" are called "+level.name);
            sources.push_back({factor.name+"="+level.name,&level.settings,group});
        }
        ++group;
    }
    if (sources.size() > max_levels)
        throw std::invalid_argument("A plan can have at most "+std::to_string(max_levels)+" levels");
    for (const auto& source : sources) check_settings(source.name,*source.settings);
    for (std::size_t i=0;i<sources.size();++i)
        for (std::size_t j=i+1;j<sources.size();++j) {
            if (sources[i].group == sources[j].group) continue;
            const auto field = shared_field(*sources[i].settings,*sources[j].settings);
            if (!field.empty())
                throw std::invalid_argument(sources[i].name+" and "+sources[j].name+" both set "+field);
        }
}

using Choice = std::map<std::string,const Plan::Level*>;

PlanCase make_case(const Plan& plan, std::size_t map, const Choice& choice) {
    PlanCase result{plan.maps[map].name,map};
    Json settings = Json::object();
    for (const auto& common : plan.common) settings.merge_patch(common.settings);
    for (const auto& [factor,level] : choice) {
        result.id += ","+factor+"="+level->name;
        result.levels.emplace(factor,level->name);
        settings.merge_patch(level->settings);
    }
    if (result.id.size() > max_id)
        throw std::invalid_argument("Use shorter names. This case name has over "+std::to_string(max_id)+
                                    " characters: "+result.id);
    result.patch = settings.value("patch",Json::object());
    result.image = camera(settings);
    return result;
}

// A map can be named like a case, as saved scenarios are. Make sure that no
// two cases end up with one name.
std::vector<PlanCase> distinct(std::vector<PlanCase> cases) {
    std::set<std::string> names;
    for (const auto& entry : cases)
        if (!names.insert(folded(entry.id)).second)
            throw std::invalid_argument("Two cases are called "+entry.id);
    return cases;
}

void check_count(const Plan& plan, Design design, std::size_t limit) {
    std::size_t per_map = 1;
    bool fits = true;
    std::string factors;
    for (const auto& factor : plan.factors) {
        const auto levels = factor.levels.size();
        factors += (factors.empty() ? "" : ", ")+factor.name+" ("+std::to_string(levels)+")";
        // Stop multiplying at the limit, long before the product overflows.
        if (design == Design::one_at_a_time)
            per_map += std::count_if(factor.levels.begin(),factor.levels.end(),
                                     [](const auto& level) { return !changes_nothing(level.settings); });
        else if (per_map > limit/levels) fits = false;
        else per_map *= levels;
    }
    if (fits && plan.maps.size() <= limit/per_map) return;
    throw std::invalid_argument(std::to_string(plan.maps.size())+(plan.maps.size() == 1 ? " map" : " maps")+
        (factors.empty() ? " make" : " and the levels of "+factors+" make")+" more than "+std::to_string(limit)+
        " cases. Use fewer, or try --one-at-a-time, --case or --max-cases");
}

PlanCase find_case(const Plan& plan, std::string_view id) {
    std::vector<PlanCase> found;
    for (std::size_t map=0;map<plan.maps.size();++map) {
        const auto& name = plan.maps[map].name;
        if (id.substr(0,name.size()) != name) continue;
        auto rest = id.substr(name.size());
        Choice choice;
        bool known = true;
        while (known && !rest.empty()) {
            const auto end = std::min(rest.find(',',1),rest.size());
            const auto part = rest.substr(1,end-1);
            const auto equals = std::min(part.find('='),part.size());
            auto named = [](std::string_view text) { return [text](const auto& item) { return item.name == text; }; };
            const auto& factors = plan.factors;
            auto factor = std::find_if(factors.begin(),factors.end(),named(part.substr(0,equals)));
            known = rest[0] == ',' && equals < part.size() && factor != factors.end();
            if (!known) break;
            auto level = std::find_if(factor->levels.begin(),factor->levels.end(),named(part.substr(equals+1)));
            known = level != factor->levels.end() && choice.emplace(factor->name,&*level).second;
            rest.remove_prefix(end);
        }
        if (known) found.push_back(make_case(plan,map,choice));
    }
    if (found.empty()) throw std::invalid_argument("Unknown case: "+std::string(id)+". --list prints the names");
    if (found.size() > 1) throw std::invalid_argument("Two cases are called "+std::string(id));
    return std::move(found.front());
}

// Objects come back sorted by name and keep one of two equal names. Read the
// names again as written, so that levels such as none, short and long stay in
// that order.
using Order = std::map<std::string,std::vector<std::string>>;
Order written_order(std::string_view text) {
    Order order;
    std::array<std::string,3> path;
    std::set<std::string> seen;
    std::size_t events = 0;
    const Json read = Json::parse(text,[&](int depth, Json::parse_event_t event, Json& value) {
        // Stop early. The parser gets slow with very many entries side by side.
        if (++events > max_events || seen.size() > max_names) throw std::invalid_argument("The plan is too large");
        if (event != Json::parse_event_t::key || depth > 3) return true;
        const auto name = value.get<std::string>();
        path[depth-1] = name;
        if (depth == 1) return true;
        const auto parent = depth == 2 ? path[0] : path[0]+"/"+path[1];
        if (!seen.insert(parent+"/"+name).second)
            throw std::invalid_argument("The plan has two entries called "+name+" in "+path[depth-2]);
        order[parent].push_back(name);
        return true;
    });
    return order;
}

const Json& named_entries(const Json& parent, const std::string& key, const char* example) {
    static const Json none = Json::object();
    if (!parent.contains(key)) return none;
    if (!parent.at(key).is_object())
        throw std::invalid_argument("Expected "+key+" to be an object such as "+example);
    return parent.at(key);
}
}

Plan read_plan(std::string_view text, const fs::path& directory) {
    auto order = written_order(text);
    const auto document = recording_json(text,32,max_events);
    require_keys(document,{"version","maps","common","factors"});
    if (document.value("version",Json()) != 1) throw std::invalid_argument("Expected \"version\": 1 in the plan");
    Plan plan;
    const auto& maps = named_entries(document,"maps",R"({"room": "maps/room.json"})");
    for (const auto& name : order["maps"]) {
        const auto& file = maps.at(name);
        if (!file.is_string() || file.get_ref<const std::string&>().empty() ||
            file.get_ref<const std::string&>().find('\0') != std::string::npos)
            throw std::invalid_argument("Expected a file name for map "+name);
        plan.maps.push_back({name,directory/file.get<std::string>()});
    }
    if (document.contains("common")) plan.common.push_back({"common",document.at("common")});
    const auto& factors = named_entries(document,"factors",R"({"light": {"dim": {"patch": {}}}})");
    for (const auto& name : order["factors"]) {
        const auto& levels = named_entries(factors,name,R"({"dim": {"patch": {}}})");
        Plan::Factor factor{name,{}};
        for (const auto& level : order["factors/"+name]) factor.levels.push_back({level,levels.at(level)});
        plan.factors.push_back(std::move(factor));
    }
    return plan;
}

std::vector<PlanCase> plan_cases(const Plan& plan, Design design, std::size_t limit) {
    check(plan);
    check_count(plan,design,limit);
    std::vector<PlanCase> cases;
    for (std::size_t map=0;map<plan.maps.size();++map) {
        if (design == Design::one_at_a_time) {
            cases.push_back(make_case(plan,map,{}));
            for (const auto& factor : plan.factors)
                for (const auto& level : factor.levels)
                    // A level without changes is the map as supplied.
                    if (!changes_nothing(level.settings)) cases.push_back(make_case(plan,map,{{factor.name,&level}}));
            continue;
        }
        std::vector<std::size_t> digits(plan.factors.size());
        for (bool more=true;more;) {
            Choice choice;
            for (std::size_t i=0;i<digits.size();++i) choice[plan.factors[i].name] = &plan.factors[i].levels[digits[i]];
            cases.push_back(make_case(plan,map,choice));
            more = false;
            for (auto i=digits.size();i-- > 0 && !more;) {
                more = ++digits[i] < plan.factors[i].levels.size();
                if (!more) digits[i] = 0;
            }
        }
    }
    return distinct(std::move(cases));
}

std::vector<PlanCase> plan_cases(const Plan& plan, const std::vector<std::string>& ids) {
    check(plan);
    std::vector<PlanCase> cases;
    for (const auto& id : ids) cases.push_back(find_case(plan,id));
    return distinct(std::move(cases));
}

CaseLevels::CaseLevels(const std::vector<Levels>& cases) : table_(cases.size()) {
    std::set<std::string> names;
    for (const auto& levels : cases) {
        for (const auto& entry : levels) names.insert(entry.first);
        single_changes_ &= levels.size() < 2;
    }
    for (const auto& name : names) {
        Factor factor{name};
        std::map<std::string,std::size_t> known;
        for (std::size_t i=0;i<cases.size();++i) {
            // A case without the factor keeps the map as supplied. That counts
            // as one more level, with an empty name.
            const auto entry = cases[i].find(name);
            const auto level = entry == cases[i].end() ? std::string() : entry->second;
            const auto [number,added] = known.emplace(level,known.size());
            if (added) {
                factor.levels.push_back(level);
                factor.cases.emplace_back();
            }
            factor.cases[number->second].push_back(i);
            table_[i].push_back(number->second);
        }
        factors_.push_back(std::move(factor));
    }
}

std::vector<std::string> CaseLevels::list(const std::vector<std::size_t>& picked) const {
    std::vector<std::string> result;
    std::vector<std::vector<std::string>> changed(factors_.size());
    for (auto index : picked) {
        bool supplied = true;
        for (std::size_t f=0;f<factors_.size();++f) {
            const auto& level = factors_[f].levels[table_[index][f]];
            if (level.empty()) continue;
            changed[f].push_back(level);
            supplied = false;
        }
        if (supplied) result.push_back("as supplied");
    }
    for (std::size_t f=0;f<factors_.size();++f) {
        const auto& [name,levels,cases] = factors_[f];
        const auto known = levels.size()-std::count(levels.begin(),levels.end(),"");
        if (changed[f].size() > 1 && changed[f].size() == known) result.push_back("any "+name);
        else if (!changed[f].empty()) {
            auto text = name+"="+changed[f][0];
            for (std::size_t i=1;i<changed[f].size();++i) text += "/"+changed[f][i];
            result.push_back(std::move(text));
        }
    }
    return result;
}

std::vector<std::string> CaseLevels::describe(const std::vector<std::size_t>& picked, std::size_t most) const {
    if (picked.size() == table_.size()) return {""};
    if (single_changes_) {
        auto text = list(picked);
        if (text.size() > most) return {};
        return text;
    }
    std::vector<bool> wanted(table_.size()), covered(table_.size());
    for (auto index : picked) wanted[index] = true;
    std::vector<std::string> result;
    for (auto index : picked) {
        if (covered[index]) continue;
        if (result.size() == most) return {};
        // Start from the levels of this case alone. Allow every other level
        // that brings in no case besides the picked ones.
        std::vector<std::vector<bool>> allowed;
        for (std::size_t f=0;f<factors_.size();++f) {
            allowed.emplace_back(factors_[f].levels.size());
            allowed[f][table_[index][f]] = true;
        }
        auto fits = [&](std::size_t other) {
            for (std::size_t f=0;f<allowed.size();++f) if (!allowed[f][table_[other][f]]) return false;
            return true;
        };
        for (std::size_t f=0;f<allowed.size();++f)
            for (std::size_t level=0;level<allowed[f].size();++level) {
                if (allowed[f][level]) continue;
                allowed[f][level] = true;
                const auto& added = factors_[f].cases[level];
                allowed[f][level] = std::all_of(added.begin(),added.end(),[&](auto i) { return wanted[i] || !fits(i); });
            }
        for (std::size_t i=0;i<table_.size();++i) if (fits(i)) covered[i] = true;

        std::string text;
        for (std::size_t f=0;f<allowed.size();++f) {
            if (std::find(allowed[f].begin(),allowed[f].end(),false) == allowed[f].end()) continue;
            std::string levels;
            for (std::size_t level=0;level<allowed[f].size();++level) {
                const auto& name = factors_[f].levels[level];
                if (allowed[f][level]) levels += (levels.empty() ? "" : "/")+(name.empty() ? "(as supplied)" : name);
            }
            text += (text.empty() ? "" : ", ")+factors_[f].name+"="+levels;
        }
        result.push_back(std::move(text));
    }
    return result;
}
}
