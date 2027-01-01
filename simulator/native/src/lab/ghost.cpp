#include "lab/ghost.hpp"
#include "lab/files.hpp"
#include "lab/images.hpp"
#include "lab/tape.hpp"
#include "sensor/jpeg.hpp"
#include "server/protocol.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

namespace sim::lab {
namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
using Time = std::int64_t; // integer milliseconds
constexpr std::size_t mib = 1024*1024;

void require(bool condition, const char* message) {
    if (!condition) throw std::invalid_argument(message);
}

Json parse(std::string_view text) {
    return recording_json(text,64,500000);
}

std::string identifier(const Json& row, const char* field) {
    auto id = row.at(field).get<std::string>();
    require(!id.empty() && id.size() <= 192 &&
            std::none_of(id.begin(), id.end(), [](unsigned char c) { return c <= 32 || c == 127; }),
            "Invalid recording identifier");
    return id;
}

Time timestamp(const Json& row, const char* field = "timestamp_ms") {
    require(row.at(field).is_number_integer(), "Expected integer millisecond timestamp");
    return static_cast<Time>(number(row, field, 0, 9007199254740991.));
}

struct Frame {
    Time time;
    Bytes jpeg;
};
struct Command {
    Time time;
    double steering, throttle; // PiRacer right positive, signed throttle
};
struct Drive {
    std::string id, format, command_source = "explicit-timeline";
    std::vector<Frame> frames;
    std::vector<Command> commands;
    ImageSize size{}, comparison{};
    std::size_t images = 0;
    Time start() const { return frames.front().time; }
    Time end() const { return frames.back().time; }
};

ImageSize comparison_size(ImageSize size) {
    double scale = std::min({1.,320./size.width,240./size.height});
    ImageSize result{int(std::round(size.width*scale)),int(std::round(size.height*scale))};
    require(result.width >= 80 && result.height >= 60, "Camera image too small or narrow for comparison");
    return result;
}

Drive read_drive(const fs::path& root, AutomaCommands selection) {
    require(fs::is_directory(fs::symlink_status(root)) &&
            fs::is_directory(fs::symlink_status(root/"frames")), "Expected recording and frames directories");
    auto header = parse(read_recording_file<std::string>(root/"manifest.json", 4*mib));
    Drive drive;
    drive.id = identifier(header, "run_id");
    drive.format = identifier(header, "schema");
    std::set<std::string> paths;
    std::size_t remaining = 64*mib;
    auto frame = [&](const Json& row) {
        auto time = timestamp(row);
        require(drive.frames.size() < 2048 && (drive.frames.empty() || (time > drive.end() &&
                time-drive.start() <= 120000)), "Frames must increase over at most 120 s (2048 frames)");
        Frame sample{time, {}};
        if (!row.at("image_path").is_null()) {
            auto path = identifier(row, "image_path");
            auto ext = fs::path(path).extension();
            require(path.rfind("frames/", 0) == 0 && path.find('/',7) == path.npos &&
                    path.find_first_of("\\:") == path.npos && (ext == ".jpg" || ext == ".jpeg") &&
                    paths.insert(path).second, "Invalid or repeated JPEG path");
            sample.jpeg = read_recording_file<Bytes>(root/path, std::min(8*mib, remaining));
            remaining -= sample.jpeg.size();
            if (!drive.images) drive.size = read_jpeg(sample.jpeg).size;
            else decode_jpeg(sample.jpeg, drive.size);
            ++drive.images;
            require(drive.images * drive.size.width * drive.size.height <= 512*mib,
                    "Recording exceeds decoded pixel limit");
        }
        drive.frames.push_back(std::move(sample));
    };
    auto request = [&](Time time, const Json& control, const char* steering = "steering") {
        require(drive.commands.size() < 10000 && (drive.commands.empty() || time > drive.commands.back().time),
                "Commands must increase (10000 maximum)");
        drive.commands.push_back({time, number(control,steering,-1,1), number(control,"throttle",-1,1)});
    };

    if (drive.format == "automa_recording_manifest") {
        auto host = identifier(header, "host_name");
        bool receipts = selection == AutomaCommands::piracer_receipts;
        drive.command_source = receipts ? "piracer-receipts" : "host-requests";
        require(header.at("entries") == "manifest.jsonl" && !header.contains("frames"),
                "Expected Automa manifest.jsonl");
        // Read the closed recording one committed row at a time. Keep the
        // overall bound and reject a partial final row or a changed file.
        auto file = root/"manifest.jsonl";
        auto unread = recording_size(file,64*mib);
        std::ifstream entries(file,std::ios::binary);
        std::string line;
        std::set<std::string> ids;
        Time last_index = -1;
        while (unread) {
            require(std::getline(entries,line) && !entries.eof() && line.size() < unread,
                    "Incomplete or uncommitted recording");
            unread -= line.size()+1;
            auto row = parse(line);
            auto id = identifier(row, "frame_id");
            auto index = timestamp(row, "frame_index");
            auto path = identifier(row, "image_path");
            require(row.at("host_name") == host && row.at("run_id") == drive.id && row.at("status") == "ok" &&
                    row.at("error").is_null() && index > last_index && ids.insert(id).second &&
                    (path == "frames/"+id+"_front_camera.jpg" || path == "frames/"+id+"_front_camera.jpeg"),
                    "Mismatched, unsuccessful or duplicate Automa frame");
            last_index = index;
            frame(row);
            auto completed = timestamp(row, "completed_at_ms");
            require(completed >= drive.end() && completed-drive.end() <= 2000, "Invalid cycle completion time");
            const auto& control = row.at("control");
            if (!receipts) {
                request(completed,control);
                continue;
            }
            // This adapter returns signed throttle and right-positive angle
            // at the software boundary. The clock cannot prove motor response.
            const auto& application = control.at("application");
            require(row.at("application").at("applied") == true && application.at("applied") == true &&
                    application.at("error").is_null(), "Expected applied PiRacer commands throughout");
            const auto& receipt = application.at("receipt");
            require(receipt.at("boundary") == "donkey_http_input", "Expected a PiRacer drive receipt");
            auto sent = timestamp(receipt,"sent_at_ms");
            require(sent >= completed && sent-drive.end() <= 2000 &&
                    sent <= timestamp(application,"delivered_at_ms"), "Inconsistent PiRacer delivery times");
            request(sent,receipt,"angle");
        }
        require(entries.peek() == std::char_traits<char>::eof() && !entries.bad(), "Recording size changed");
    } else {
        require(drive.format == "piracer-ghost-v1", "Unsupported recording schema");
        require_keys(header, {"schema","run_id","frames","commands"});
        require(header.at("frames").is_array() && header.at("commands").is_array(), "Expected recording arrays");
        for (const auto& row : header.at("frames")) {
            require_keys(row, {"timestamp_ms","image_path"});
            frame(row);
        }
        for (const auto& row : header.at("commands")) {
            require_keys(row, {"timestamp_ms","steering","throttle"});
            request(timestamp(row),row);
        }
        if (!drive.commands.empty() && !drive.frames.empty())
            require(drive.commands.back().time <= drive.end(), "Request beyond recording");
    }
    require(drive.frames.size() >= 2 && drive.images && !drive.commands.empty(), "Missing frames, JPEGs or requests");
    Time previous = drive.start();
    for (auto& cmd : drive.commands) {
        require(cmd.time >= previous && cmd.time-previous <= 2000, "Request out of range or gap above 2 s");
        previous = cmd.time;
    }
    require(drive.end()-previous <= 2000, "Last request would be held over 2 s");
    drive.comparison = comparison_size(drive.size);
    return drive;
}

// Labels live outside the command stream. They never set spawn, steer,
// interpolate the camera or modify the replay clock.
struct Motion {
    std::string source;
    std::vector<std::optional<Pose2>> poses;
    std::size_t count = 0;
};

Motion read_motion(const fs::path& root, const Drive& drive) {
    Motion motion;
    motion.poses.resize(drive.frames.size());
    auto path = root/"motion.json";
    if (!fs::exists(fs::symlink_status(path))) return motion;
    auto doc = parse(read_recording_file<std::string>(path, mib));
    require_keys(doc, {"run_id","source","poses"});
    motion.source = identifier(doc, "source");
    const auto& poses = doc.at("poses");
    require(doc.at("run_id") == drive.id && poses.is_array() && !poses.empty(),
            "Expected independent poses for this run");
    std::size_t i = 0;
    for (const auto& row : poses) {
        require_keys(row, {"timestamp_ms","x","z","heading_radians"});
        auto time = timestamp(row);
        while (i < drive.frames.size() && drive.frames[i].time < time) ++i;
        require(i < drive.frames.size() && drive.frames[i].time == time,
                "Motion must match increasing, unique capture times");
        motion.poses[i++] = Pose2{{number(row,"x",-1000,1000), number(row,"z",-1000,1000)},
                                  number(row,"heading_radians",-2*pi,2*pi)};
        ++motion.count;
    }
    return motion;
}

void check_split(const Drive& train, const Drive& evaluation, const Motion& labels, const Motion& measured) {
    auto last = [](const Drive& d) { return std::max(d.end(), d.commands.back().time); };
    require(train.id != evaluation.id && (last(train) < evaluation.start() || last(evaluation) < train.start()),
            "Training and evaluation require distinct run IDs and disjoint clock intervals");
    std::set<std::string_view> images;
    auto bytes = [](const Frame& f) { return std::string_view(reinterpret_cast<const char*>(f.jpeg.data()), f.jpeg.size()); };
    for (auto& f : train.frames) if (!f.jpeg.empty()) images.insert(bytes(f));
    for (auto& f : evaluation.frames) if (!f.jpeg.empty())
        require(!images.count(bytes(f)), "Reused JPEG across training and evaluation");

    // Also catch a copied trajectory with a different camera encoding,
    // absolute time origin, ID or frame sampling outside the labels.
    auto positions = [](const Drive& d, const Motion& m) {
        std::vector<std::tuple<Time,double,double>> result;
        for (std::size_t i = 0; i < m.poses.size(); ++i) {
            if (!m.poses[i]) continue;
            auto p = m.poses[i]->position;
            result.emplace_back(d.frames[i].time-d.start(),p.x,p.z);
        }
        return result;
    };
    require(labels.count != measured.count || !labels.count ||
            positions(train,labels) != positions(evaluation,measured),
            "Reused timed positions across training and evaluation");
}

// A tick starts at k / fps. Commands round up to that boundary and frames
// round down to the last completed tick. All rounding uses elapsed integers.
struct Timeline {
    int fps;
    std::vector<std::size_t> ticks, starts;
    std::vector<Input> inputs;
    std::vector<int> request_index;
    std::size_t unused = 0;

    Timeline(const Drive& drive, int rate) : fps(rate) {
        for (auto& frame : drive.frames) ticks.push_back((frame.time-drive.start())*fps/1000);
        for (auto& cmd : drive.commands)
            starts.push_back(std::min(ticks.back(), std::size_t(((cmd.time-drive.start())*fps+999)/1000)));
        starts.push_back(ticks.back());
        inputs.resize(ticks.back(), {false,false,0,0});
        request_index.resize(inputs.size(), -1);
        for (std::size_t i = 0; i < drive.commands.size(); ++i) {
            auto& cmd = drive.commands[i];
            if (starts[i] == starts[i+1]) ++unused;
            for (auto k = starts[i]; k < starts[i+1]; ++k) {
                inputs[k] = {cmd.throttle>0,cmd.throttle<0,-cmd.steering,std::abs(cmd.throttle)};
                request_index[k] = int(i);
            }
        }
        require(unused < drive.commands.size(), "Recording contains no complete tick under a request");
    }
};

std::size_t scored_poses(const Motion& m, const Timeline& t) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < m.poses.size(); ++i)
        if (m.poses[i] && t.ticks[i]) ++count;
    return count;
}

Json coverage(const Drive& d, const Motion& m, const Timeline& t) {
    auto scored = scored_poses(m,t);
    return {{"run_id",d.id},{"format",d.format},{"elapsed_ms",d.end()-d.start()},
            {"steps",t.inputs.size()},{"frames",d.frames.size()},{"images",d.images},
            {"missing_images",d.frames.size()-d.images},{"width",d.size.width},{"height",d.size.height},
            {"command_source",d.command_source},{"requests",d.commands.size()},{"unused_requests",t.unused},{"initial_neutral_steps",t.starts[0]},
            {"poses",m.count},{"missing_poses",d.frames.size()-m.count},
            {"scored_poses",scored},{"motion",scored ? "measured-poses" : "no-motion-ground-truth"},
            {"source",m.count ? Json(m.source) : Json(nullptr)}};
}

struct Parameters { double speed, acceleration; };

Json tuning(Parameters p) {
    return {{"fullSpeed",p.speed},{"acceleration",p.acceleration}};
}

struct Residual {
    std::vector<Vec> offsets;
    double sum = 0;
    double rms() const { return std::sqrt(sum/offsets.size()); }
};

// Search only the two longitudinal parameters. Use a cheap world copy per
// candidate with the same validated geometry and untouched initial state.
Json fit(const World& initial, const Drive& train, const Motion& motion, int fps, Parameters& best) {
    Timeline timeline(train,fps);
    std::set<std::size_t> ticks;
    std::optional<Vec> first;
    double span = 0;
    for (std::size_t i = 0; i < motion.poses.size(); ++i) {
        if (!motion.poses[i] || !timeline.ticks[i]) continue;
        ticks.insert(timeline.ticks[i]);
        auto p = motion.poses[i]->position;
        if (!first) first = p;
        span = std::max(span,std::hypot(p.x-first->x,p.z-first->z));
    }
    require(ticks.size() >= 4 && span > .01, "Fit needs measured travel at four or more distinct post-spawn ticks");

    int evaluations = 0;
    auto evaluate = [&](Parameters p) {
        ++evaluations;
        World world = initial;
        auto& rc = world.configuration.fidelity.rc;
        rc.full_speed = p.speed;
        rc.acceleration = p.acceleration;
        Residual result;
        for (std::size_t i = 0; i < motion.poses.size(); ++i) {
            if (!motion.poses[i] || !timeline.ticks[i]) continue;
            while (world.frame < timeline.ticks[i]) {
                world.input = timeline.inputs[world.frame];
                world.step();
            }
            auto actual = motion.poses[i]->position;
            Vec e{world.pose.position.x-actual.x,world.pose.position.z-actual.z};
            result.offsets.push_back(e);
            result.sum += e.x*e.x + e.z*e.z;
        }
        return result;
    };

    constexpr double low = .25, max_speed = 6, max_acceleration = 20;
    require(best.speed >= low && best.speed <= max_speed && best.acceleration >= low &&
            best.acceleration <= max_acceleration, "Baseline RC settings outside fitting range");
    auto residual = evaluate(best);
    double before = residual.rms();
    auto consider = [&](Parameters candidate) {
        auto next = evaluate(candidate);
        if (next.sum >= residual.sum) return false;
        residual = std::move(next);
        best = candidate;
        return true;
    };
    for (int v = 0; v <= 8; ++v)
        for (int a = 0; a <= 8; ++a)
            consider({low+(max_speed-low)*v/8,low+(max_acceleration-low)*a/8});

    // Bounded Gauss-Newton refinement with finite differences and backtracking.
    for (int iteration = 0; iteration < 12; ++iteration) {
        double dv = best.speed < max_speed-.0001 ? .0001 : -.0001;
        double da = best.acceleration < max_acceleration-.0001 ? .0001 : -.0001;
        auto speed = evaluate({best.speed+dv,best.acceleration});
        auto accel = evaluate({best.speed,best.acceleration+da});
        double vv = 0, va = 0, aa = 0, vr = 0, ar = 0;
        for (std::size_t i = 0; i < residual.offsets.size(); ++i) {
            auto e = residual.offsets[i], v = speed.offsets[i], a = accel.offsets[i];
            auto accumulate = [&](double r, double sv, double sa) {
                double v = (sv-r)/dv, a = (sa-r)/da;
                vv += v*v; va += v*a; aa += a*a;
                vr += v*r; ar += a*r;
            };
            accumulate(e.x,v.x,a.x);
            accumulate(e.z,v.z,a.z);
        }
        double determinant = vv*aa-va*va;
        require(vv > 1e-12 && aa > 1e-12 && determinant > 1e-8*vv*aa,
                "Training did not distinguish speed and acceleration");
        double speed_step = (va*ar-aa*vr)/determinant;
        double accel_step = (va*vr-vv*ar)/determinant;
        if (std::hypot(speed_step,accel_step) < 1e-9) break;
        bool improved = false;
        for (double scale = 1; scale >= 1./64 && !improved; scale *= .5)
            improved = consider({std::clamp(best.speed+scale*speed_step,low,max_speed),
                                 std::clamp(best.acceleration+scale*accel_step,low,max_acceleration)});
        if (!improved) break;
    }
    return {{"coverage",coverage(train,motion,timeline)},{"evaluations",evaluations},
            {"objective_poses",residual.offsets.size()},{"before_position_rmse",before},
            {"after_position_rmse",residual.rms()},
            {"at_bound",best.speed == low || best.speed == max_speed ||
                        best.acceleration == low || best.acceleration == max_acceleration}};
}

// Average whole source pixels in non-overlapping bins. No crop, geometric
// registration or color alignment based on the simulator output.
Bytes reference_image(const Frame& frame, ImageSize from, ImageSize to) {
    auto rgb = decode_jpeg(frame.jpeg,from);
    if (from.width == to.width && from.height == to.height) return rgb;
    Bytes small(to.width*to.height*3);
    for (int y = 0; y < to.height; ++y) {
        int top = y*from.height/to.height, bottom = (y+1)*from.height/to.height;
        for (int x = 0; x < to.width; ++x) {
            int left = x*from.width/to.width, right = (x+1)*from.width/to.width;
            int count = (right-left)*(bottom-top);
            int sum[3]{};
            for (int j = top; j < bottom; ++j)
                for (int i = left; i < right; ++i)
                    for (int c = 0; c < 3; ++c) sum[c] += rgb[3*(j*from.width+i)+c];
            for (int c = 0; c < 3; ++c) small[3*(y*to.width+x)+c] = (sum[c]+count/2)/count;
        }
    }
    return small;
}

Bytes side_by_side(const std::vector<const Bytes*>& panels, ImageSize size) {
    Bytes image;
    image.reserve(panels.size()*panels.front()->size());
    for (int y = 0; y < size.height; ++y) {
        for (const auto& panel : panels) {
            auto row = panel->begin()+3*y*size.width;
            image.insert(image.end(),row,row+3*size.width);
        }
    }
    return encode_jpeg(image,{int(panels.size())*size.width,size.height},.9);
}

Json pose(Pose2 p) {
    return {{"x",p.position.x},{"z",p.position.z},{"heading_radians",p.rotation}};
}

struct Replay {
    World world;
    Tape tape;
    Separation separation;
    VehiclePose rendered{};
    Bytes simulated;
    double angle_squared = 0, rgb_sum = 0;
    Rendering rendering;
    uint64_t rendered_step = 0, rendered_objects = 0;
    Replay(World initial, Rendering rendering)
        : world(std::move(initial)), tape(world.configuration.document), rendering(rendering) {}

    Json sample(const Timeline& timeline, std::size_t i, const std::optional<Pose2>& measured,
                std::vector<const Bytes*>& panels, ImageSize size, const Renderer& renderer) {
        while (world.frame < timeline.ticks[i]) {
            world.input = timeline.inputs[world.frame];
            world.step();
            tape.append(world);
        }
        auto direction = world.pose.direction;
        Pose2 predicted{world.pose.position,std::atan2(direction.z,direction.x)};
        auto applied = world.applied_input();
        Json result = {{"pose",pose(predicted)},{"position_error",nullptr},{"abs_heading_error_rad",nullptr},
                       {"speed",world.fidelity_state().applied_speed},{"rgb_mae",nullptr},
                       {"motor",(int(applied.forward)-int(applied.reverse))*applied.throttle},
                       {"servo_right",-applied.steering}};
        if (measured) {
            auto angle = std::remainder(predicted.rotation-measured->rotation,2*pi);
            if (world.frame) {
                separation.measure(predicted.position, measured->position);
                angle_squared += angle*angle;
            }
            result["position_error"] = std::hypot(predicted.position.x-measured->position.x,
                                                  predicted.position.z-measured->position.z);
            result["abs_heading_error_rad"] = std::abs(angle);
        }
        if (!panels.empty()) {
            // Intrinsics and image size stay fixed. A contact can move a
            // prop without moving the camera.
            // Duplicate ticks and stationary poses can reuse one exact
            // simulated view. Score every camera observation independently.
            if (simulated.empty() || rendered.position.x != world.pose.position.x ||
                rendered.position.z != world.pose.position.z || rendered.direction.x != direction.x ||
                rendered.direction.z != direction.z || rendered_objects != world.object_motion().revision ||
                (rendering != Rendering::standard && rendered_step != world.frame)) {
                auto jpeg = render_jpeg(world,renderer,{size.width,size.height,.8,Device::native,rendering});
                rendered_step = world.frame;
                rendered_objects = world.object_motion().revision;
                simulated = decode_jpeg(jpeg,size);
                rendered = world.pose;
            }
            panels.push_back(&simulated);
            const auto& camera = *panels.front();
            double sum = 0;
            for (std::size_t j = 0; j < camera.size(); ++j)
                sum += std::abs(camera[j]-simulated[j]);
            double mae = sum/camera.size();
            rgb_sum += mae;
            result["rgb_mae"] = mae;
        }
        return result;
    }

    Json finish(const fs::path& path, std::size_t images, std::size_t poses) const {
        tape.save(path);
        auto& rc = world.configuration.fidelity.rc;
        return {{"rc",tuning({rc.full_speed,rc.acceleration})},{"simulated",tape.evaluator()},
                {"rgb_mae",rgb_sum/images},{"position_rmse",poses ? Json(separation.rms()) : Json(nullptr)},
                {"heading_rmse_rad",poses ? Json(std::sqrt(angle_squared/poses)) : Json(nullptr)}};
    }
};

void write_requests(const fs::path& root, const Drive& d, const Timeline& t) {
    std::ostringstream requests;
    for (std::size_t i = 0; i < d.commands.size(); ++i) {
        auto& cmd = d.commands[i];
        Json row = {{"index",i},{"elapsed_ms",cmd.time-d.start()},{"steering",cmd.steering},
                    {"throttle",cmd.throttle},{"start_step",t.starts[i]},{"end_step",t.starts[i+1]}};
        requests << row.dump() << '\n';
    }
    write_recording_file(root/"requests.jsonl",requests.str());
}

Json compare(const fs::path& root, const Drive& d, const Motion& m, const Renderer& renderer,
             World initial, const std::optional<Parameters>& fitted, Rendering rendering) {
    Timeline timeline(d,int(initial.configuration.fps));
    auto size = d.comparison;
    Replay before(std::move(initial),rendering);
    std::optional<Replay> after;
    if (fitted) {
        // Only drivetrain settings change. Keep the immutable map and
        // sampler shared so alternating views reuse the same lighting index.
        World tuned = before.world;
        auto& config = tuned.configuration;
        config.document["fidelity"]["rc"].update(tuning(*fitted));
        config.fidelity = read_fidelity(config.document.at("fidelity"));
        write_recording_file(root/"fitted-map.json",config.document.dump(2)+"\n");
        after.emplace(std::move(tuned),rendering);
    }
    write_requests(root,d,timeline);
    fs::create_directory(root/"images");
    std::ostringstream rows, gallery;
    gallery << std::fixed << std::setprecision(4);
    for (std::size_t i = 0; i < d.frames.size(); ++i) {
        auto& frame = d.frames[i];
        auto tick = timeline.ticks[i];
        auto elapsed = frame.time-d.start();
        auto cmd = tick ? timeline.request_index[tick-1] : -1;
        Bytes camera;
        std::vector<const Bytes*> panels;
        if (!frame.jpeg.empty()) {
            camera = reference_image(frame,d.size,size);
            panels.push_back(&camera);
        }
        Json row = {{"index",i},{"elapsed_ms",elapsed},{"step",tick},
                    {"residual_ms",elapsed-1000.*tick/timeline.fps},
                    {"last_step_request",cmd < 0 ? Json(nullptr) : Json(cmd)},{"image",nullptr},
                    {"measured",m.poses[i] ? pose(*m.poses[i]) : Json(nullptr)},
                    {"before",before.sample(timeline,i,m.poses[i],panels,size,renderer)},{"after",nullptr}};
        if (after) row["after"] = after->sample(timeline,i,m.poses[i],panels,size,renderer);
        gallery << "<section><h2>Frame " << i << " &middot; " << elapsed << " ms &middot; step " << tick << "</h2>";
        if (!panels.empty()) {
            std::string path = "images/"+std::to_string(i)+".jpg";
            write_recording_file(root/path, side_by_side(panels,size));
            row["image"] = path;
            gallery << "<div><b>Camera</b><b>Baseline</b>" << (after ? "<b>Fitted</b>" : "") << "</div>"
                    << "<img loading=lazy src=\"" << path << "\" alt=\"Synchronized camera comparison\">";
        } else gallery << "<p>Missing camera image</p>";
        auto metric = [&](const char* name) {
            gallery << row.at("before").at(name).get<double>();
            if (after) gallery << " &rarr; " << row.at("after").at(name).get<double>();
        };
        if (!panels.empty()) {
            gallery << "<p>RGB MAE ";
            metric("rgb_mae");
            gallery << "</p>";
        }
        if (m.poses[i]) {
            gallery << "<p>Position error (U) ";
            metric("position_error");
            gallery << " &middot; heading error (rad) ";
            metric("abs_heading_error_rad");
            gallery << "</p>";
        } else gallery << "<p>No measured pose</p>";
        gallery << "</section>\n";
        rows << row.dump() << '\n';
    }
    write_recording_file(root/"frames.jsonl", rows.str());
    auto scored = scored_poses(m,timeline);
    auto baseline = before.finish(root/"before.tape.json",d.images,scored);
    auto fitted_result = after ? after->finish(root/"after.tape.json",d.images,scored) : Json(nullptr);
    std::ostringstream page;
    page << std::fixed << std::setprecision(4);
    page << "<!doctype html><meta charset=utf-8><title>PiRacer ghost</title>"
            "<style>body{margin:auto;max-width:960px;padding:1em;background:#12212d;color:white;"
            "font:16px system-ui}h2{font-size:1em;color:#85dcd6}section{border-top:1px solid #486070}"
            "div{display:flex;text-align:center}b{flex:1}img{width:100%;margin-top:.5em}a{color:#8adfff}"
            "td,th{padding:.5em;text-align:right}table{background:#1e3648;width:100%;margin-bottom:1em}</style>"
            "<h1>PiRacer ghost &middot; " << (after ? "held-out drive" : "comparison") << "</h1>"
         << "<p>" << d.images << " images and " << m.count << " measured poses in " << d.frames.size()
         << " frames. " << (scored ? "Motion scores exclude step zero." : "No motion ground truth.")
         << " Commands: " << d.command_source << ". "
         << (d.command_source == "host-requests" ? "Requests include any unapplied controls. " : "")
         << "Commands do not establish vehicle motion. <a href=summary.json>Summary</a></p>"
            "<table><tr><th>RC</th><th>Speed (U/s)</th><th>Accel (U/s²)</th><th>RGB MAE</th>"
            "<th>Position RMSE (U)</th><th>Heading RMSE (rad)</th></tr>";
    auto metrics = [&](const char* name, const Json& result) {
        page << "<tr><th>" << name << "</th><td>" << result.at("rc").at("fullSpeed").get<double>()
             << "</td><td>" << result.at("rc").at("acceleration").get<double>() << "</td>";
        for (auto key : {"rgb_mae","position_rmse","heading_rmse_rad"}) {
            page << "<td>";
            if (result.at(key).is_null()) page << "n/a";
            else page << result.at(key).get<double>();
            page << "</td>";
        }
        page << "</tr>";
    };
    metrics("Baseline",baseline);
    if (after) metrics("Fitted",fitted_result);
    page << "</table>" << gallery.str();
    write_recording_file(root/"index.html",page.str());
    return {{"coverage",coverage(d,m,timeline)},{"comparison_width",size.width},{"comparison_height",size.height},
            {"before",baseline},{"after",fitted_result}};
}
} // namespace

Json run_ghost(const Json& map, const fs::path& evaluation, const fs::path& output,
               std::shared_ptr<const AssetCatalog> assets, const Renderer& renderer,
               std::optional<fs::path> training, AutomaCommands commands, Rendering rendering) {
    RecordingOutput result(output);
    auto config = map;
    if (config.contains("fidelity")) read_fidelity(config.at("fidelity"));
    config["fidelity"]["driveModel"] = "rc";
    World initial(config,assets);
    auto fps = initial.configuration.fps;
    require(fps == std::floor(fps) && fps <= 240, "Ghost expects integer map fps through 240");
    auto drive = read_drive(evaluation,commands);
    auto motion = read_motion(evaluation,drive);
    Json report = {{"schema","piracer-ghost-report-v1"},{"fps",int(fps)},{"training",nullptr}};
    if (photographic(rendering)) report["rendering"] = rendering_name(rendering);
    if (rendering == Rendering::picar) report["surfaceVersion"] = 2;
    std::optional<Parameters> fitted;
    if (training) {
        auto train = read_drive(*training,commands);
        auto labels = read_motion(*training,train);
        check_split(train,drive,labels,motion);
        auto& rc = initial.configuration.fidelity.rc;
        fitted = Parameters{rc.full_speed,rc.acceleration};
        report["training"] = fit(initial,train,labels,int(fps),*fitted);
    }
    report["evaluation"] = compare(result.directory(),drive,motion,renderer,std::move(initial),fitted,rendering);
    write_recording_file(result.directory()/"summary.json",report.dump(2)+"\n");
    result.finish();
    return report;
}
}
