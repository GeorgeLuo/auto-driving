#include "lab/comparison.hpp"
#include "lab/clearance.hpp"
#include "lab/files.hpp"
#include "lab/lockstep.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t max_record_bytes = 16*1024*1024, max_policies = 4, max_drives = 2000;
constexpr std::size_t max_total_steps = 5000000; // as in tools/compare.py

void expect(bool ok, const std::string& message) {
    if (!ok) throw std::invalid_argument(message);
}

std::size_t count(const Json& object, const char* key, std::size_t low, std::size_t high) {
    const auto& value = object.at(key);
    expect(value.is_number_unsigned() && value.get<std::uint64_t>() >= low && value.get<std::uint64_t>() <= high,
           std::string("Invalid number in runs.json: ")+key);
    return value.get<std::size_t>();
}

// Names become part of paths and terminal lines. They can hold nothing that
// has a meaning in either.
std::string word(const Json& value) {
    const auto text = value.is_string() ? value.get<std::string>() : "";
    auto allowed = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               std::string_view("_.,+=-").find(c) != std::string_view::npos;
    };
    expect(!text.empty() && text.size() <= 200 && std::all_of(text.begin(),text.end(),allowed),
           "Invalid name in runs.json");
    return text;
}

std::string name(const Json& value) {
    const auto text = word(value);
    expect(std::string_view(".,+=-").find(text[0]) == std::string_view::npos,"Invalid name in runs.json");
    return text;
}

// The Python runner owns these digests. Replay checks agreement and the
// simulator trajectory without having to render all the observations again.
std::string digest(const Json& value) {
    const auto text = value.is_string() ? value.get<std::string>() : "";
    expect(text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string::npos,
           "Invalid digest in runs.json");
    return text;
}

Json read_record(const fs::path& directory) {
    const auto file = directory/"runs.json";
    expect(fs::exists(fs::symlink_status(file)),"There is no runs.json in "+directory.string()+". It is not a comparison");
    auto record = recording_json(read_recording_file<std::string>(file,max_record_bytes),16,2000000);
    require_keys(record,{"schemaVersion","kind","classification","complete","schedule","policies","check","runs"});
    expect(record.at("schemaVersion") == 1 && record.at("kind") == "policy-runs" &&
           record.at("classification") == "non-sensor" && record.at("complete").is_boolean() &&
           record.at("runs").is_array() && record.at("runs").size() <= max_drives,
           "Expected a version 1 record of tools/compare.py");
    return record;
}

std::string folded(std::string text) {
    for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return text;
}

bool same_image(const ImageRequest& a, const ImageRequest& b) {
    return a.width == b.width && a.height == b.height && a.quality == b.quality && a.rendering == b.rendering;
}

// A drive that failed can end between an image and its action.
void check_schedule(const Tape& tape, const PolicyRun& run, const PolicyRuns& plan) {
    const auto decisions = count(run.record,"decisions",0,plan.decisions);
    const bool regular = tape.size() == decisions*plan.steps &&
                         (!run.complete() || (decisions == plan.decisions && tape.lockstep()->frames.size() == decisions)) &&
                         follows_schedule(tape,plan.steps,plan.delay);
    expect(regular,"The tape does not follow the recorded schedule");
}

MeasuredDrive replay_drive(Tape tape, const std::shared_ptr<const AssetCatalog>& assets,
                           std::shared_ptr<const World>& start, const std::atomic_bool* stop) {
    World world(tape.configuration(),assets);
    auto candidate = start ? start : std::make_shared<const World>(world);
    Tape measured(tape.configuration());
    MeasuredDrive drive{std::move(tape)};
    drive.path.push_back(world.pose.position);
    drive.closest_gap = nearest(world).gap;
    bool touching = false;
    for (std::size_t i=0;i<drive.tape.size();++i) {
        if (stop && *stop) throw Stopped{};
        world.input = drive.tape.input_at(i);
        world.step();
        measured.append(world);
        drive.path.push_back(world.pose.position);
        const bool contact = world.last_step.contact_limited;
        if (contact && !touching) drive.contacts.push_back(i+1);
        if (contact && !drive.first_contact) drive.first_contact = world.simulation_time;
        touching = contact;
        // The collision test stops a hair before the surface.
        const double gap = contact ? 0 : nearest(world).gap;
        if (gap < drive.closest_gap) {
            drive.closest_gap = gap;
            drive.closest_seconds = world.simulation_time;
        }
    }
    drive.end = world.pose;
    expect(measured.evaluator() == drive.tape.evaluator(),"The tape does not replay exactly with this build and its assets");
    start = std::move(candidate);
    return drive;
}

void read_evidence(PolicyRun& run, PolicyCase& entry, const std::string& expected, const PolicyRuns& plan,
                   const fs::path& directory, const std::shared_ptr<const AssetCatalog>& assets, const std::atomic_bool* stop) {
    try {
        const auto& file = run.record.at("tape");
        if (file.is_null()) {
            expect(!run.complete(),"There is no tape");
            return;
        }
        expect(file == expected,"Unexpected tape name");
        const auto path = directory/expected;
        // Both components are known. Walking up until equality can miss a
        // directory whose spelling includes a trailing separator.
        for (const auto& folder : {directory/"tapes",path.parent_path()})
            expect(!fs::is_symlink(fs::symlink_status(folder)),"The tape is in a linked directory");
        expect(fs::is_regular_file(fs::symlink_status(path)),"The tape is missing or linked");
        auto tape = Tape::load(path);
        expect(tape.lockstep().has_value() && tape.evaluator().at("trace32") == run.record.at("trace32"),
               "The tape belongs to another drive");
        check_schedule(tape,run,plan);
        expect(same_image(tape.lockstep()->image,entry.image) &&
               (!entry.start || tape.configuration() == entry.start->configuration.document),
               "The drive has another map or camera than the others of its case");
        const auto& first = run.record.at("firstImageSha256");
        std::string image;
        if (!first.is_null()) image = digest(first);
        expect(tape.lockstep()->frames.empty() == image.empty(),"Missing or unexpected first image");
        expect(entry.first_image.empty() || image.empty() || image == entry.first_image,
               "The drive began with another image than the others of its case");
        if (run.complete()) digest(run.record.at("digest"));

        // A corrupt first tape must never define the start for the others.
        run.measured = replay_drive(std::move(tape),assets,entry.start,stop);
        if (entry.first_image.empty()) entry.first_image = std::move(image);
    } catch (const std::exception& error) {
        run.problem = error.what();
    }
}

std::vector<PolicyCase> read_cases(const Json& check, std::size_t policies) {
    std::vector<PolicyCase> cases;
    for (const auto& item : check.at("selected")) {
        PolicyCase entry{name(item.at("id")),name(item.at("map"))};
        expect(item.at("levels").is_object() && item.at("warnings").is_array(),"Invalid case in runs.json");
        auto id = entry.map;
        for (const auto& [factor,level] : item.at("levels").items()) {
            const auto value = word(level);
            entry.levels.emplace(word(Json(factor)),value);
            id += ","+factor+"="+value;
        }
        expect(entry.id == id,"Case name and conditions disagree in runs.json");
        for (const auto& code : item.at("warnings")) entry.warnings.push_back(word(code));
        const auto& image = item.at("image");
        require_keys(image,{"width","height","quality","rendering","surfaceVersion"});
        entry.image = image_request(image);
        expect(image.at("width") == entry.image.width && image.at("height") == entry.image.height &&
               image.at("quality") == entry.image.quality && image.at("rendering") == rendering_name(entry.image.rendering) &&
               (entry.image.rendering == Rendering::picar ? image.at("surfaceVersion") == 2 : !image.contains("surfaceVersion")),
               "Invalid checked camera in runs.json");
        entry.series.resize(policies);
        cases.push_back(std::move(entry));
    }
    return cases;
}
}

bool holds_policy_runs(const fs::path& directory) {
    return fs::exists(fs::symlink_status(directory/"runs.json")) && !fs::exists(fs::symlink_status(directory/"manifest.json"));
}

PolicyRuns read_policy_record(const fs::path& directory) {
    PolicyRuns result{read_record(directory)};
    try {
        result.checksum = recording_checksum(result.record.dump());
        const auto runs = std::move(result.record.at("runs"));
        result.record.erase("runs");
        const auto& schedule = result.record.at("schedule");
        result.decisions = count(schedule,"decisions",1,Tape::max_steps);
        result.steps = count(schedule,"steps",1,1200);
        result.repeats = count(schedule,"repeats",1,10);
        result.delay = count(schedule,"delay",0,result.steps-1);
        expect(std::max(result.delay,result.steps-result.delay) <= Lockstep::max_action_steps &&
               result.decisions*result.steps <= Tape::max_steps,"Invalid schedule in runs.json");
        const auto& names = result.record.at("policies");
        const auto policies = names.size();
        const auto& check = result.record.at("check");
        const auto& selected = check.at("selected");
        digest(check.at("reportSha256"));
        const auto cases = count(check,"cases",1,max_drives);
        expect(check.at("unusable").is_array(),"Invalid check in runs.json");
        const auto planned = selected.size()*policies*result.repeats;
        expect(names.is_array() && policies >= 1 && policies <= max_policies && selected.is_array() &&
               !selected.empty() && selected.size()+check.at("unusable").size() <= cases &&
               planned <= max_drives && planned*result.decisions*result.steps <= max_total_steps,
               "Too many or too few drives in runs.json");
        result.cases = read_cases(check,policies);

        std::map<std::string,std::size_t> case_index, policy_index;
        std::set<std::string> unique_cases, unique_policies;
        for (std::size_t i=0;i<result.cases.size();++i) {
            const auto& id = result.cases[i].id;
            expect(unique_cases.insert(folded(id)).second,"Duplicate case in runs.json");
            case_index.emplace(id,i);
        }
        for (const auto& item : names) {
            const auto policy = name(item.at("name"));
            expect(policy.size() <= 40 && policy.find_first_of(",=") == std::string::npos,"Invalid name in runs.json");
            expect(unique_policies.insert(folded(policy)).second,"Duplicate policy in runs.json");
            policy_index.emplace(policy,result.policies.size());
            result.policies.push_back(policy);
        }
        for (const auto& record : runs) {
            const auto index = case_index.at(name(record.at("case")));
            auto& entry = result.cases[index];
            const auto whom = policy_index.at(name(record.at("policy")));
            const auto& policy = result.policies[whom];
            auto& repeats = entry.series[whom].runs;
            const auto repeat = count(record,"repeat",1,result.repeats);
            expect(repeat == repeats.size()+1,"Drives in runs.json are out of order");
            expect(record.at("status") == "complete" || (record.at("status") == "failed" && record.at("reason").is_string()),
                   "Unknown status in runs.json");
            const auto log = record.value("log",Json());
            expect(log.is_null() || log == "logs/"+entry.id+"/"+policy+"-"+std::to_string(repeat)+".txt",
                   "Unexpected log name in runs.json");
            repeats.emplace_back(PolicyRun{record});
        }
        expect(result.record.at("complete") == (runs.size() == planned),"Incorrect completion flag in runs.json");
    } catch (const std::out_of_range&) {
        throw std::invalid_argument("Incomplete or unknown entry in runs.json");
    } catch (const Json::exception&) {
        throw std::invalid_argument("Incomplete or unknown entry in runs.json");
    }
    return result;
}

void check_policy_case(const PolicyRuns& plan, PolicyCase& entry, const fs::path& directory,
                       const std::shared_ptr<const AssetCatalog>& assets, const std::atomic_bool* stop) {
    // The runner finishes a repeat with every policy before the next one.
    for (std::size_t repeat=0;repeat<plan.repeats;++repeat)
        for (std::size_t policy=0;policy<entry.series.size();++policy) {
            auto& runs = entry.series[policy].runs;
            if (repeat >= runs.size()) continue;
            const auto tape = "tapes/"+entry.id+"/"+plan.policies[policy]+"-"+std::to_string(repeat+1)+".json";
            read_evidence(runs[repeat],entry,tape,plan,directory,assets,stop);
        }
    for (auto& series : entry.series) series.assess(plan.repeats);
}

PolicyRuns read_policy_runs(const fs::path& directory, std::shared_ptr<const AssetCatalog> assets) {
    auto runs = read_policy_record(directory);
    for (auto& entry : runs.cases) check_policy_case(runs,entry,directory,assets);
    return runs;
}

bool follows_schedule(const Tape& tape, std::size_t steps, std::size_t delay) {
    if (!tape.lockstep() || !tape.lockstep()->decoded || delay >= steps ||
        std::max(delay,steps-delay) > Lockstep::max_action_steps) return false;
    const auto& frames = tape.lockstep()->frames;
    const auto decisions = tape.size()/steps;
    bool regular = tape.size()%steps == 0 && frames.size() >= decisions && frames.size() <= decisions+1;
    for (std::size_t i=0;i<frames.size();++i) regular &= frames[i] == i*steps;
    // The delayed prefix holds the previous command, initially neutral.
    // Exposures alone cannot establish when a decision reached the car.
    Input held{false,false,0,0};
    for (std::size_t i=0;regular && i<tape.size();++i) {
        const auto command = tape.input_at(i);
        if (i%steps == delay) held = command;
        else regular = same_command(held,command);
    }
    return regular;
}

bool same_command(const Input& a, const Input& b) {
    return a.forward == b.forward && a.reverse == b.reverse && a.steering == b.steering && a.throttle == b.throttle;
}

std::optional<std::size_t> first_difference(const Tape& a, const Tape& b) {
    for (std::size_t i=0;i<std::min(a.size(),b.size());++i) if (!same_command(a.input_at(i),b.input_at(i))) return i;
    return std::nullopt;
}

namespace {
double seconds_at(const Tape& tape, std::size_t step) { return double(step)/tape.configuration().at("fps").get<double>(); }
}

std::optional<Repeat> compare_repeats(const std::vector<PolicyRun>& runs) {
    if (runs.size() < 2) return std::nullopt;
    Repeat result{true};
    const auto& first = runs[0];
    for (std::size_t i=1;i<runs.size();++i) {
        const auto& next = runs[i];
        if (!first.measured || !next.measured) {
            // Two drives that failed in the same way before the first image also agree.
            if (!first.measured && !next.measured && first.problem.empty() && next.problem.empty() && first.record.at("status") == next.record.at("status") &&
                first.record.value("reason",Json()) == next.record.value("reason",Json())) continue;
            return std::nullopt;
        }
        const auto& a = first.measured->tape;
        const auto& b = next.measured->tape;
        const auto step = first_difference(a,b);
        const bool commands = !step && a.size() == b.size();
        if (commands && first.complete() == next.complete() &&
            first.record.value("digest",Json()) == next.record.value("digest",Json()) &&
            first.record.value("reason",Json()) == next.record.value("reason",Json())) continue;
        const auto at = step ? std::optional(seconds_at(a,*step)) : commands ? std::nullopt
                      : std::optional(seconds_at(a,std::min(a.size(),b.size())));
        if (result.same || (at && (!result.differs_at || *at < *result.differs_at))) result.differs_at = at;
        result.same = false;
        result.same_commands &= commands;
    }
    return result;
}

void Series::assess(std::size_t planned) {
    repeat = compare_repeats(runs);
    if (std::any_of(runs.begin(),runs.end(),[](const auto& run) { return !run.problem.empty(); })) ending = Ending::broken;
    else if (std::any_of(runs.begin(),runs.end(),[](const auto& run) { return !run.complete(); })) ending = Ending::failed;
    else if (runs.size() != planned) ending = Ending::missing;
    else if (planned > 1 && (!repeat || !repeat->same)) ending = Ending::different;
    else ending = runs.front().measured->first_contact ? Ending::contact : Ending::clear;
}

std::optional<PairedDrives> pair_drives(const Series& first, const Series& second) {
    if (!first.result() || !second.result()) return std::nullopt;
    const auto& a = *first.result()->measured;
    const auto& b = *second.result()->measured;
    PairedDrives pair;
    pair.steps = std::min(a.tape.size(),b.tape.size());
    if (const auto step = first_difference(a.tape,b.tape)) pair.differs_at = seconds_at(a.tape,*step);
    for (std::size_t i=1;i<=pair.steps;++i) pair.gap.measure(a.path[i],b.path[i]);
    return pair;
}
}
