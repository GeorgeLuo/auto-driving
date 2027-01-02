#pragma once
#include "core/json.hpp"
#include "sensor/profile.hpp"
#include <cstddef>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace sim::lab {
// Maps and the conditions to try them under. Settings are an object with an
// optional scenario `patch` and optional `image` options for the front camera.
// Two sources can never set the same field. The factors stay independent, and
// the order in which they apply makes no difference.
struct Plan {
    struct Map { std::string name; std::filesystem::path file; };
    struct Level { std::string name; Json settings; };
    struct Factor { std::string name; std::vector<Level> levels; };
    std::vector<Map> maps{};
    std::vector<Level> common{}; // for every case, named after their source
    std::vector<Factor> factors{};
};

// One map under one choice of levels. The ID names the map and every choice,
// sorted by factor. A factor that is missing leaves the map as supplied.
using Levels = std::map<std::string,std::string>;
struct PlanCase {
    std::string id;
    std::size_t map = 0; // index in Plan::maps
    Levels levels{};
    Json patch{};
    ImageRequest image{};
};

// Map files are relative to the directory of the plan.
Plan read_plan(std::string_view text, const std::filesystem::path& directory);

// Every combination, or each map as supplied and then with one level at a
// time. Both follow the order of the plan, with the last factor changing
// fastest, and refuse to make more cases than the limit.
enum class Design { combinations, one_at_a_time };
std::vector<PlanCase> plan_cases(const Plan& plan, Design design, std::size_t limit);
std::vector<PlanCase> plan_cases(const Plan& plan, const std::vector<std::string>& ids);

// Explains which cases of a map were picked. Each text names the levels that
// matter, such as "light=dim, mount=down/up", and holds for every case that has
// them. Together the texts cover exactly the picked cases. An empty text means
// all cases. There is no text at all if it would take more than `most`. Cases
// that change one thing each need no combinations, so their texts just list
// the changes, such as "as supplied", "light=dim" and "any lag".
class CaseLevels {
public:
    explicit CaseLevels(const std::vector<Levels>& cases);
    std::vector<std::string> describe(const std::vector<std::size_t>& picked, std::size_t most) const;
private:
    struct Factor {
        std::string name;
        std::vector<std::string> levels{};
        std::vector<std::vector<std::size_t>> cases{}; // with each level
    };
    std::vector<Factor> factors_;
    std::vector<std::vector<std::size_t>> table_; // level of each factor, for each case
    bool single_changes_ = true;
    std::vector<std::string> list(const std::vector<std::size_t>& picked) const;
};
}
