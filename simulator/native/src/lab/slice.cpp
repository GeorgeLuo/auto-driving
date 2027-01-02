#include "lab/slice.hpp"
#include "lab/files.hpp"
#include "core/json.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t mib = 1024*1024;
constexpr std::size_t max_index = 2147483647;
constexpr std::size_t camera = 0, proposal = 4, action = 6, delivery = 7, slam = 8;

void check(bool ok, const char* message) {
    if (!ok) throw std::invalid_argument(message);
}

// Only fixed files and one relative image name can be opened. No links,
// arbitrary manifest locations, generation sources or uploaded plugins.
bool regular(const fs::path& path) {
    auto status = fs::symlink_status(path);
    check(!fs::exists(status) || fs::is_regular_file(status),"Expected a regular recording file");
    return fs::is_regular_file(status);
}

fs::path image_path(const Slice& slice, const std::string& name) {
    std::string folder = slice.lab ? "images/" : "frames/";
    auto start = name.compare(0,folder.size(),folder) == 0 ? folder.size() : 0;
    check((start || !slice.lab) && name.size() > start && name.size() <= 255 &&
          name[start] != '.' && name.find_first_of("/\\:",start) == std::string::npos &&
          std::none_of(name.begin(),name.end(),[](unsigned char c){ return c < 32 || c == 127; }),
          "Unsafe recording image path");
    if (start)
        check(!fs::is_symlink(fs::symlink_status(slice.directory/folder.substr(0,start-1))),
              "Linked image directory");
    auto path = slice.directory/name;
    regular(path);
    return path;
}

Json parse(std::string_view text) {
    return recording_json(text,39,400000);
}

Json document(const fs::path& path) {
    return parse(read_recording_file<std::string>(path,8*mib));
}

// Read exactly through the requested end. Prefix rows need no parsing.
// In the append-only host format a missing final newline means no commit.
class Lines {
    std::ifstream file_;
    std::vector<char> buffer_;
    std::size_t scanned_{};
public:
    Lines(const fs::path& path, std::size_t skip) : buffer_(2*mib+1) {
        check(regular(path),"Missing recording stream");
        file_.open(path,std::ios::binary);
        check(bool(file_),"Cannot open recording stream");
        check(skip <= 250000,"Recording prefix exceeds row limit");
        while (skip--) check(next(),"Slice starts after recording");
    }

    bool next() {
        file_.getline(buffer_.data(),buffer_.size());
        scanned_ += file_.gcount();
        check(scanned_ <= 128*mib && !file_.bad() && (!file_.fail() || file_.eof()),
              "Recording stream exceeds read limit or failed");
        return !file_.eof();
    }

    Json row() const { return parse({buffer_.data(),std::size_t(file_.gcount()-1)}); }
};

const Json& field(const Json& obj, const char* key) {
    static const Json absent;
    auto it = obj.find(key);
    return it == obj.end() ? absent : *it;
}

std::string label(const Json& value) {
    if (!value.is_string()) return {};
    const auto& str = value.get_ref<const std::string&>();
    return str.size() <= 192 ? str : str.substr(0,189)+"...";
}

std::size_t integer(const Json& value, std::size_t limit = max_index) {
    check(value.is_number_unsigned() && value.get<std::uint64_t>() <= limit,
          "Missing or invalid recording integer");
    return value.get<std::size_t>();
}

double numeric(const Json& value) {
    check(value.is_number() && std::abs(value.get<double>()) <= 9e15,"Invalid recorded value");
    return value.get<double>();
}

std::string fixed(double value, int digits = 3) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(digits) << value;
    return out.str();
}

std::string metric(const Json& value) {
    return value.is_number() ? fixed(numeric(value)) : "--";
}

std::string controls(const Json& value) {
    const auto& s = field(value,"steering");
    const auto& t = field(value,"throttle");
    if (!s.is_number() || !t.is_number()) return {};
    std::string gear;
    if (field(value,"forward") == true) gear = " FWD";
    if (field(value,"reverse") == true) gear = " REV";
    return metric(s)+" / "+metric(t)+gear;
}

// Keep a bounded, pageable text excerpt rather than retaining entire plugin
// documents. Preserve the field path when several plugins publish similar data.
void describe(std::string& out, const Json& value, const std::string& key = {}) {
    constexpr std::size_t limit = 2400;
    if (out.size() >= limit || value.is_null()) return;
    if (value.is_structured() && !value.empty()) {
        for (const auto& entry : value.items()) {
            auto name = entry.key().substr(0,60);
            if (name == "schema" || name == "frame_id") continue;
            describe(out,entry.value(),key.empty() ? name : key+"."+name);
            if (out.size() >= limit) return;
        }
        return;
    }
    out += key+"  ";
    if (value.is_structured()) out += "empty";
    else if (value.is_string()) out += label(value);
    else if (value.is_number_float()) {
        std::ostringstream summary;
        summary << std::setprecision(6) << value.get<double>();
        out += summary.str();
    } else out += value.dump();
    out += "\n";
    if (out.size() >= limit) {
        out.resize(limit);
        out += "... truncated";
    }
}

void image(SliceFrame& frame, const Slice& slice, const Json& value) {
    if (value.is_null()) return;
    check(value.is_string(),"Invalid image name");
    frame.image = value.get<std::string>();
    image_path(slice,frame.image);
}

void append(Slice& slice, SliceFrame frame) {
    check(frame.time_ms >= 0 && (slice.frames.empty() ||
          (frame.index > slice.frames.back().index && frame.time_ms >= slice.frames.back().time_ms)),
          "Frame indices must increase and time cannot go backwards");
    slice.frames.push_back(std::move(frame));
}

std::size_t lab_start(const Json& header) {
    const auto& kind = field(header,"kind");
    check(field(header,"schemaVersion") == 1 && (kind == "branch" || kind == "player" || kind == "lockstep"),
          "Expected a player, lockstep or branch episode with schema version 1");
    return integer(field(header,"first"));
}

void read_lab(Slice& slice, const Json& header, std::size_t first, std::size_t count) {
    slice.lab = true;
    const auto start = lab_start(header);
    auto steps = integer(field(header,"steps"));
    check(first >= start && first-start < steps,"Slice outside episode");
    count = std::min(count,steps-(first-start));
    auto image_source = label(field(header,"imageSource"));
    // In a trial, "feedback" denotes closed-loop acquisition. Reserve
    // the feedback label in the desktop for the annotation editor.
    if (image_source == "feedback") image_source = "closed loop";
    slice.source = label(field(header,"controller"))+" / "+image_source;
    slice.expected = {int(integer(field(header,"width"),4096)),int(integer(field(header,"height"),4096))};
    check(slice.expected.width && slice.expected.height,"Invalid camera size");
    std::string capture;
    describe(capture,field(header,"device"),"device");
    describe(capture,field(header,"stride"),"stride");
    describe(capture,field(header,"capture"),"capture");
    Lines observations(slice.directory/"observations.jsonl",first-start);
    std::optional<Lines> evaluator;
    if (regular(slice.directory/"evaluator.jsonl")) evaluator.emplace(slice.directory/"evaluator.jsonl",first-start);
    for (std::size_t i=0;i<count;++i) {
        check(observations.next(),"Incomplete observations");
        auto row = observations.row();
        SliceFrame frame;
        frame.index = integer(field(row,"step"));
        check(frame.index == first+i,"Misaligned observations");
        frame.time_ms = numeric(field(row,"timeSeconds"))*1000;
        auto& sensor = frame.details[camera];
        image(frame,slice,field(row,"image"));
        if (!frame.image.empty()) {
            check(frame.image == episode_image(frame.index),"Unexpected image for step");
            frame.image_hash = integer(field(row,"imageHash"),UINT32_MAX);
        }
        describe(sensor.output,field(row,"sample"));
        describe(sensor.output,field(row,"dtSeconds"),"dt seconds");
        sensor.output += capture;
        frame.proposed = controls(field(row,"proposal"));
        frame.requested = controls(field(row,"command"));
        frame.applied = controls(field(row,"applied"));
        check(!frame.requested.empty() && !frame.applied.empty(),"Missing episode controls");
        describe(frame.details[proposal].output,field(row,"proposal"));
        auto& decision = frame.details[action];
        decision.reason = label(field(row,"reason"));
        if (!field(row,"decisionUs").is_null()) {
            decision.duration_ms = numeric(field(row,"decisionUs"))/1000.;
            check(*decision.duration_ms >= 0,"Negative decision timing");
        }
        describe(decision.output,field(row,"command"),"command");
        describe(decision.output,field(row,"previousCommand"),"previous");
        describe(frame.details[delivery].output,field(row,"applied"),"applied");
        describe(frame.details[delivery].output,field(row,"previousApplied"),"previous");
        if (evaluator) {
            check(evaluator->next(),"Incomplete evaluator stream");
            auto result = evaluator->row();
            check(integer(field(result,"step")) == frame.index && field(result,"classification") == "non-sensor",
                  "Misaligned or unclassified evaluator row");
            const auto& pose = field(result,"nextPose");
            const auto& contact = field(result,"contactLimited");
            check(contact.is_boolean(),"Invalid evaluator contact");
            frame.contact = contact == true;
            frame.outcome = std::string(frame.contact ? "Limited" : "No limit")+"   X "+metric(field(pose,"x"))+
                "  Z "+metric(field(pose,"z"))+"   Speed "+metric(field(result,"appliedSpeed"))+
                "\nTravel "+metric(field(result,"signedDistance"))+"   Yaw "+metric(field(result,"yawDelta"))+
                "   Lag "+metric(field(result,"lagRemainingMs"))+" ms";
        }
        append(slice,std::move(frame));
    }
}

void timing(SliceFrame& frame, const Json& value) {
    auto duration = [](const Json& item) -> std::optional<double> {
        const auto& ms = field(item,"duration_ms");
        if (ms.is_null()) return {};
        double time = numeric(ms);
        check(time >= 0,"Negative cycle timing");
        return time;
    };
    frame.cycle_ms = duration(value);
    const auto& steps = field(value,"steps");
    if (!steps.is_array()) return;
    for (const auto& step : steps) {
        for (std::size_t i=1;i<=action;++i) {
            if (field(step,"step") != slice_tabs[i]) continue;
            auto& detail = frame.details[i];
            detail.duration_ms = duration(step);
            const auto& plugins = field(step,"plugins");
            if (!plugins.empty()) describe(detail.output,plugins,"plugin");
        }
    }
}

// Join the CLI's optional single-step report by position and identity.
// "steps" is the selection, never the observed record.
void attach_report(Json& entry, const Json& row, const std::string& step) {
    for (auto key : {"frame_id","frame_index","timestamp_ms","image_path"})
        check(field(entry,key) == field(row,key),"Inspection report identity mismatch");
    entry[step] = field(row,"record");
    for (auto key : {"timing","observation","memory"})
        if (row.contains(key)) entry[key] = row[key];
}

// Show key outputs before large measurement arrays or candidate histories.
void summary(std::string& text, const Json& record) {
    for (auto key : {"status","selector_id","command"}) describe(text,field(record,key),key);
    auto& signals = field(record,"signals");
    if (signals.is_array()) {
        for (std::size_t i=0;i<std::min<std::size_t>(4,signals.size());++i)
            describe(text,field(signals[i],"value"),label(field(signals[i],"signal_id")));
    }
    auto& things = field(record,"things");
    if (things.is_array()) {
        text += "Things  "+std::to_string(things.size())+"\n";
        for (std::size_t i=0;i<std::min<std::size_t>(3,things.size());++i)
            describe(text,field(things[i],"label"),"thing");
    }
    auto& plugins = field(record,"plugins");
    if (plugins.is_array() && !plugins.empty()) {
        for (auto key : {"health","record_count","summary"})
            describe(text,field(field(plugins.front(),"state"),key),key);
    }
}

// Candidate evidence precedes plan selection. In particular, a candidate's
// command alone cannot establish what the host selected or delivered.
void proposals(SliceDetail& detail, const Json& candidates) {
    if (!candidates.is_array() || candidates.empty()) return;
    if (detail.reason.empty() && candidates.size() == 1) {
        auto reason = label(field(candidates.front(),"reason"));
        if (!reason.empty()) detail.reason = "Candidate / "+reason;
    }
    for (std::size_t i=0;i<std::min<std::size_t>(3,candidates.size());++i) {
        const auto& candidate = candidates[i];
        auto key = "Candidate "+std::to_string(i+1)+" ";
        describe(detail.output,field(candidate,"plugin_id"),key+"plugin");
        describe(detail.output,field(candidate,"confidence"),key+"confidence");
        auto command = controls(field(candidate,"command"));
        if (!command.empty()) detail.output += key+"steer / throttle  "+command+"\n";
        describe(detail.output,field(candidate,"reason"),key+"reason");
    }
}

void read_entry(Slice& slice, const Json& row, std::size_t position) {
    SliceFrame frame;
    frame.index = row.contains("frame_index") ? integer(row["frame_index"]) : position;
    auto& timestamp = field(row,"timestamp_ms");
    check(timestamp.is_number_unsigned(),"Missing recorded capture time");
    frame.time_ms = numeric(timestamp);
    image(frame,slice,field(row,"image_path"));
    auto& sensor = frame.details[camera];
    sensor.reason = label(field(row,"absence_reason"));
    for (auto key : {"frame_id","timestamp_ms","completed_at_ms","mode","user_steering","user_throttle"})
        describe(sensor.output,field(row,key),key);
    const auto& context = field(field(row,"context"),"metadata");
    for (auto key : {"runtime","capture_sequence","simulator_frame_index","control_application"})
        describe(sensor.output,field(context,key),key);
    describe(sensor.output,field(row,"control_application_change"),"prior history");
    timing(frame,field(row,"timing"));
    for (std::size_t i=1;i<=action;++i) {
        auto& detail = frame.details[i];
        auto& record = field(row,slice_tabs[i]);
        detail.reason = label(field(record,"reason"));
        if (detail.reason.empty()) detail.reason = label(field(record,"error"));
        if (record.is_null()) detail.output += "Output unavailable\n";
        else {
            if (i == proposal) proposals(detail,field(record,"candidates"));
            if (i < action) summary(detail.output,record);
            describe(detail.output,record);
        }
    }
    // A plan or candidate does not establish application. Only the host's
    // current application record confirms delivery. The prior control window
    // (control_application_change) is history, never this frame's result.
    auto& authority = field(field(row,"action"),"authority");
    auto& authorized = field(authority,"authorized_output");
    auto& control = field(row,"control");
    frame.proposed = controls(field(authority,"proposed"));
    if (frame.proposed.empty()) frame.proposed = controls(field(field(row,"plan"),"command"));
    frame.requested = controls(control);
    if (frame.requested.empty()) frame.requested = controls(authorized);
    auto& reason = frame.details[action].reason;
    if (reason.empty()) reason = label(field(authorized,"reason"));
    if (reason.empty()) reason = label(field(control,"reason"));

    auto& report = field(row,"application");
    auto& receipt = field(control,"application");
    auto& application = report.is_null() ? receipt : report;
    auto& applied = field(application,"applied");
    auto& result = frame.details[delivery];
    result.reason = label(field(application,"reason"));
    if (applied == true) {
        frame.applied = controls(application);
        if (frame.applied.empty()) frame.applied = controls(field(application,"control"));
    }
    frame.outcome = applied == true ? "Applied" : applied == false ? "Not applied" : "Application unknown";
    frame.outcome += "   "+label(field(application,"mode"))+"   "+label(field(row,"status"));
    auto error = label(field(row,"error"));
    if (!error.empty() || !result.reason.empty()) frame.outcome += "\n"+(error.empty() ? result.reason : error);
    auto& transport = field(receipt,"receipt");
    auto& ack = field(field(field(transport,"ack"),"payload"),"result");
    describe(result.output,field(ack,"effectiveFrameIndex"),"Ack effective frame");
    describe(result.output,field(transport,"payload"),
             field(transport,"boundary") == "chase_ws_input" ? "sent Chase +left" : "sent");
    describe(result.output,field(transport,"throttle_semantics"),"throttle");
    const auto& completed = field(row,"completed_at_ms");
    const auto& delivered = field(receipt,"delivered_at_ms");
    if (completed.is_number() && delivered.is_number())
        describe(result.output,numeric(delivered)-numeric(completed),"delivery minus completion ms");
    describe(result.output,application);
    for (auto key : {"delivered_at_ms","receipt","error"}) describe(result.output,field(receipt,key),key);
    describe(result.output,field(row,"error"),"cycle error");

    // Only explicit outputs belong here. Never substitute simulator pose,
    // memory state, plugin selection, or an assumed map for a SLAM result.
    auto& mapping = frame.details[slam].output;
    for (const Json* source : {&row,&field(row,"memory"),&field(row,"observation")}) {
        describe(mapping,field(*source,"slam"),"slam");
        describe(mapping,field(*source,"slam_output"),"slam output");
    }
    if (mapping.empty()) mapping = "SLAM output unavailable\n";
    describe(mapping,field(row,"known_map"),"stipulated map");
    append(slice,std::move(frame));
}

void read_automa(Slice& slice, const Json& header, std::size_t first, std::size_t count) {
    if (header.contains("entries")) {
        check(header["entries"] == "manifest.jsonl" && field(header,"schema") == "automa_recording_manifest",
              "Expected an Automa host recording");
        slice.source = "Automa / host";
        Lines lines(slice.directory/"manifest.jsonl",first);
        for (std::size_t i=0;i<count && lines.next();++i) {
            auto row = lines.row();
            for (auto key : {"run_id","host_name"})
                check(field(row,key) == field(header,key),"Recording identity mismatch");
            read_entry(slice,row,first+i);
        }
    } else {
        const auto& frames = field(header,"frames");
        check(frames.is_array(),"Unsupported recording format");
        slice.source = "Automa / inline";
        Json report;
        std::string step;
        if (regular(slice.directory/"report.json")) {
            report = document(slice.directory/"report.json");
            step = label(field(report,"step"));
            check(std::find(slice_tabs.begin()+1,slice_tabs.begin()+7,step) != slice_tabs.begin()+7 &&
                  field(report,"schema") == step+"_inspect" && field(report,"frames").is_array(),
                  "Unsupported inspection report");
            slice.source = "Inspect / "+step;
        }
        std::size_t next = 0;
        const auto& records = field(report,"frames");
        for (auto i=first;i<frames.size() && i-first<count;++i) {
            auto row = frames[i];
            check(row.is_object(),"Expected an inline frame");
            while (next < records.size() && integer(field(records[next],"position")) < i) ++next;
            if (next < records.size() && integer(field(records[next],"position")) == i)
                attach_report(row,records[next++],step);
            read_entry(slice,row,i);
        }
    }
    check(!slice.frames.empty(),"No committed recording frames at requested position");
}

Json manifest(const fs::path& root) {
    auto directory = root.lexically_normal();
    if (!directory.has_filename() && directory.has_relative_path()) directory = directory.parent_path();
    check(!root.empty() && fs::is_directory(fs::symlink_status(directory)),"Expected a recording directory");
    return document(root/"manifest.json");
}
}

Inspection read_slice(const fs::path& path, std::size_t first, std::size_t count, const fs::path& compare) {
    check(first <= max_index && count && count <= 2000,"Invalid slice range");
    Inspection result;
    auto left = manifest(path);
    result.a.directory = path;
    Json right;
    if (field(left,"kind") == "fork") {
        check(compare.empty() && field(left,"schemaVersion") == 1,"Open an individual branch to compare");
        result.cut = integer(field(left,"cut"));
        auto steps = integer(field(left,"steps"));
        result.a.directory = path/"a";
        result.b.emplace().directory = path/"b";
        left = manifest(result.a.directory);
        right = manifest(result.b->directory);
        for (const auto* branch : {&left,&right})
            check(field(*branch,"kind") == "branch" && lab_start(*branch) == *result.cut &&
                  integer(field(*branch,"steps")) == steps,"Fork branch mismatch");
    } else if (!compare.empty()) {
        result.b.emplace().directory = compare;
        right = manifest(compare);
    }
    const bool lab = left.contains("kind");
    if (result.b) check(lab == right.contains("kind"),"Incompatible recording clocks");
    if (!first && lab) first = std::max(lab_start(left),result.b ? lab_start(right) : std::size_t{});
    auto read = lab ? read_lab : read_automa;
    read(result.a,left,first,count);
    if (result.b) {
        auto& frames = result.a.frames;
        auto& other = result.b->frames;
        read(*result.b,right,first,frames.size());
        frames.resize(other.size());
        for (std::size_t i=0;i<frames.size();++i)
            check(frames[i].index == other[i].index && std::abs(frames[i].time_ms-other[i].time_ms) < .0001,
                  "Comparison requires matching frame indices and capture times");
    }
    return result;
}

std::vector<unsigned char> slice_jpeg(const Slice& slice, std::size_t position) {
    const auto& frame = slice.frames.at(position);
    check(!frame.image.empty(),"No image recorded");
    auto path = image_path(slice,frame.image);
    auto ext = path.extension().string();
    check(ext == ".jpg" || ext == ".jpeg" || ext == ".JPG" || ext == ".JPEG","JPEG required");
    auto jpeg = read_recording_file<std::vector<unsigned char>>(path,8*mib);
    if (frame.image_hash)
        check(recording_checksum(jpeg) == *frame.image_hash,"JPEG checksum mismatch");
    return jpeg;
}
}
