#include "lab/lockstep.hpp"
#include "core/fields.hpp"
#include "lab/files.hpp"
#include "lab/images.hpp"
#include "server/protocol.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <istream>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <string>
#include <utility>

namespace sim::lab {
namespace {
struct StaleFrame : std::invalid_argument { using std::invalid_argument::invalid_argument; };

void reject_nulls(const Json& patch) {
    if (patch.is_null()) throw std::invalid_argument("A patch cannot contain null");
    if (patch.is_structured()) for (const auto& value : patch) reject_nulls(value);
}

// Objects of a map are lists. Address one entry by its ID, so that it can
// change while all others stay as they are.
std::size_t entry(const Json& list, const std::string& id, const std::string& path) {
    std::size_t found = list.size(), count = 0;
    std::string known;
    for (std::size_t i=0;i<list.size();++i) {
        const auto name = list[i].is_object() ? list[i].find("id") : list[i].end();
        if (!list[i].is_object() || name == list[i].end() || !name->is_string()) continue;
        const auto& text = name->get_ref<const std::string&>();
        if (text == id) {
            if (found != list.size()) throw std::invalid_argument("Two objects in "+path+" are called "+id+". Give them different IDs first");
            found = i;
        }
        if (++count <= 12) known += (known.empty() ? "" : ", ")+text;
    }
    if (found != list.size()) return found;
    if (count) throw std::invalid_argument(path+" has no object called "+id+". It has "+known+
        (count > 12 ? " and "+std::to_string(count-12)+" more" : ""));
    throw std::invalid_argument(path+(list.empty() ? " is empty, so a patch cannot change "+id+" in it"
                                                   : " is a list without IDs. A patch has to replace all of it"));
}

void merge(Json& target, const Json& patch, const std::string& path) {
    if (!patch.is_object()) {
        target = patch;
        return;
    }
    const bool list = target.is_array();
    if (!list && !target.is_object()) target = Json::object();
    for (auto change = patch.begin();change != patch.end();++change) {
        const auto at = field_path(path,change.key());
        if (!list) {
            merge(target[change.key()],change.value(),at);
            continue;
        }
        const auto index = entry(target,change.key(),path);
        const auto& fields = change.value();
        if (!fields.is_object()) throw std::invalid_argument(at+R"( must be an object with the fields to change, such as {"x": 1})");
        if (fields.contains("id")) throw std::invalid_argument("A patch cannot rename "+at);
        if (!fields.contains("remove")) merge(target[index],fields,at);
        else if (fields.size() == 1 && fields.at("remove") == true) target.erase(index);
        else throw std::invalid_argument(at+R"( can only be removed with {"remove": true} and no other field)");
    }
}

Json read_request(std::string_view text) {
    if (text.size() > Lockstep::max_request)
        throw std::invalid_argument("A request can have at most "+std::to_string(Lockstep::max_request)+" bytes");
    try {
        return recording_json(text,1,32);
    } catch (const std::exception&) {
        throw std::invalid_argument("Expected one JSON object with distinct fields on each line");
    }
}

std::uint64_t counter(const Json& request, const char* key) {
    const auto& value = request.at(key);
    if (!value.is_number_unsigned()) throw std::invalid_argument(std::string(key)+" must be a nonnegative integer");
    return value.get<std::uint64_t>();
}
}

Json varied_scene(Json scene, const Json& patch) {
    if (!patch.is_object()) throw std::invalid_argument("Expected a JSON object as a patch");
    reject_nulls(patch);
    merge(scene,patch,"");
    return scene;
}

World spawned(Json scene, std::shared_ptr<const AssetCatalog> assets) {
    if (scene.is_object()) scene.erase("tour");
    World world(scene,std::move(assets));
    world.playing = false;
    return world;
}

Lockstep::Lockstep(Json scene, std::shared_ptr<const AssetCatalog> assets, std::shared_ptr<const Renderer> renderer,
                   LockstepOptions options)
    : world_(spawned(std::move(scene),std::move(assets))),
      tape_(world_.configuration.document,options.image,options.decoded),
      renderer_(std::move(renderer)), options_(options) {
    if (!renderer_ || options_.max_steps < 1 || options_.max_steps > Tape::max_steps)
        throw std::invalid_argument("Invalid renderer or step limit");
}

Json Lockstep::ready() const {
    return {{"type","ready"},{"version",1},{"format",options_.decoded ? "rgb8" : "jpeg"},
            {"width",options_.image.width},{"height",options_.image.height},
            {"stepSeconds",world_.next_step_interval()}};
}

Json Lockstep::stamped(const char* type) const {
    return {{"type",type},{"frameIndex",world_.frame},{"simulationTimeSeconds",world_.simulation_time},
            {"simulationTimeMs",std::llround(world_.simulation_time*1000)}};
}

std::size_t Lockstep::accept_action(const Json& request) {
    require_keys(request,{"type","frameIndex","steps","motion","steering","throttle"});
    for (const char* key : {"frameIndex","steps","motion","steering","throttle"})
        if (!request.contains(key)) throw std::invalid_argument(std::string("Missing field: ")+key);
    const auto steps = counter(request,"steps");
    if (steps < 1 || steps > max_action_steps)
        throw std::invalid_argument("steps must be from 1 to "+std::to_string(max_action_steps));
    if (!request.at("motion").is_string()) throw std::invalid_argument("motion must be a string");
    if (counter(request,"frameIndex") != world_.frame)
        throw StaleFrame("frameIndex must be the current frame");
    // The live protocol owns the meaning and limits of the controls. It
    // changes them only after checking all three.
    command(world_,"set-chaser-input",{{"motion",request.at("motion")},{"steering",request.at("steering")},
                                       {"throttle",request.at("throttle")}});
    return steps;
}

Lockstep::Reply Lockstep::respond(std::string_view text) {
    if (closed_) throw std::logic_error("The session has closed");
    std::string type;
    std::size_t steps = 0;
    // Only the client's own mistakes are answered. A failure to simulate or
    // render afterwards ends the session and is reported to the launcher.
    auto refuse = [&](const char* code, const char* message) -> Reply {
        auto header = stamped("error");
        header["code"] = code;
        header["message"] = message;
        return {std::move(header)};
    };
    try {
        const auto request = read_request(text);
        type = request.value("type",Json()).is_string() ? request.at("type").get<std::string>() : "";
        if (type == "act") steps = accept_action(request);
        else if (type == "observe" || type == "close") require_keys(request,{"type"});
        else throw std::invalid_argument("type must be observe, act or close");
    } catch (const StaleFrame& error) {
        return refuse("stale_frame",error.what());
    } catch (const std::exception& error) {
        return refuse("invalid_request",error.what());
    }

    if (type == "observe") {
        if (!exposure_) {
            const auto& image = options_.image;
            auto bytes = render_jpeg(world_,*renderer_,image);
            if (options_.decoded) bytes = decode_jpeg(bytes,{image.width,image.height});
            exposure_ = std::make_shared<const Image>(std::move(bytes));
            tape_.record_exposure();
        }
        auto header = stamped("observation");
        header["bytes"] = exposure_->size();
        return {std::move(header),exposure_};
    }
    // An action runs for exactly the steps it asked for, or not at all.
    const bool spent = steps > options_.max_steps-tape_.size();
    if (type == "close" || spent) {
        closed_ = true;
        auto header = stamped("closed");
        header["reason"] = spent ? "step_limit" : "requested";
        return {std::move(header)};
    }
    exposure_.reset(); // Time advances even if the vehicle stays still.
    for (std::size_t i=0;i<steps;++i) {
        world_.step();
        tape_.append(world_);
    }
    return {stamped("action")};
}

void serve(Lockstep& session, std::istream& input, std::ostream& output) {
    auto send = [&](const Lockstep::Reply& reply) {
        output << reply.header.dump() << '\n';
        if (reply.image)
            output.write(reinterpret_cast<const char*>(reply.image->data()),static_cast<std::streamsize>(reply.image->size()));
        output.flush();
        if (!output) throw std::runtime_error("The client stopped reading");
    };
    send({session.ready()});
    // Keep one byte beyond the limit, so the session can refuse a longer line.
    std::array<char,Lockstep::max_request+2> line;
    while (!session.closed()) {
        input.getline(line.data(),line.size());
        auto length = static_cast<std::size_t>(input.gcount());
        if (input.eof() && length == 0) return;
        if (input.fail() && !input.eof() && !input.bad() && length == line.size()-1) {
            input.clear();
            input.ignore(std::numeric_limits<std::streamsize>::max(),'\n');
        } else if (length) {
            --length; // the newline
        }
        if (input.eof() || !input) throw std::runtime_error("The input ended inside a request");
        send(session.respond({line.data(),length}));
    }
}
}
