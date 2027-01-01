#include "server/observer.hpp"
#include <cmath>
#include <stdexcept>

namespace sim {
namespace {
uint64_t counter(const Json& object, const char* key) {
    const auto& value = object.at(key);
    if (!value.is_number_unsigned())
        throw std::invalid_argument(std::string("Invalid observer counter: ") + key);
    return value.get<uint64_t>();
}
}

Json observer_update(const World& world, const Json& request) {
    auto motion = world.fidelity_state();
    auto applied = world.applied_input();
    Json update = {
        {"classification","non-sensor"},{"version",1},{"frameIdentity",world.identity()},
        {"configurationRevision",world.revision},{"simulationTimeSeconds",world.simulation_time},
        {"playing",world.playing},{"appliedCommandSequence",world.applied_command_sequence},
        {"pose",vehicle_pose_json(world.pose)},
        {"contactLimited",world.last_step.contact_limited},{"distance",world.last_step.signed_distance},
        {"speed",motion.applied_speed},{"motorSpeed",motion.motor_speed},{"lagMs",motion.lag_remaining_ms},
        {"steering",applied.steering},{"duty",applied.throttle*(int(applied.forward)-int(applied.reverse))}
    };
    if (world.tracks_objects()) update["objectMotion"] = world.object_state();
    if (request.value("epoch",std::string{}) != world.epoch ||
        !request.contains("revision") || request.at("revision") != world.revision)
        update["settings"] = world.configuration.document;
    return update;
}

World observer_world(const Json& update, const World* previous, std::shared_ptr<const AssetCatalog> assets) {
    const auto& identity = update.at("frameIdentity");
    if (update.at("version") != 1 || update.at("classification") != "non-sensor" ||
        identity.at("gameId") != "chase") throw std::invalid_argument("Unexpected observer format");
    auto epoch = identity.at("simulationEpoch").get<std::string>();
    auto frame = counter(identity,"frameIndex"), revision = counter(update,"configurationRevision");
    double time = number(update,"simulationTimeSeconds",0,1e12);
    bool same = previous && previous->epoch == epoch;
    if (epoch.empty() || epoch.size() > 128 || (same && (previous->frame > frame ||
        previous->revision > revision || previous->simulation_time > time)))
        throw std::invalid_argument("Invalid observer timeline");
    // Install an entire validated scene at each map/config boundary. Never
    // accept a pose against the wrong collision map or stale lens sampler.
    bool changed = !same || previous->revision != revision;
    if (changed != update.contains("settings")) throw std::invalid_argument("Observer settings mismatch");
    if (changed && !assets) throw std::invalid_argument("Observer settings require an asset catalog");
    World view = changed ? World(update.at("settings"),std::move(assets)) : *previous;
    view.epoch = std::move(epoch);
    view.frame = frame;
    view.revision = revision;
    view.simulation_time = time;
    view.playing = update.at("playing").get<bool>();
    view.applied_command_sequence = counter(update,"appliedCommandSequence");
    const auto& p = update.at("pose");
    view.pose = {{number(p,"x",-1000,1000),number(p,"z",-1000,1000)},
                 {number(p,"directionX",-1.001,1.001),number(p,"directionZ",-1.001,1.001)}};
    if (std::abs(std::hypot(view.pose.direction.x,view.pose.direction.z)-1) > .000001)
        throw std::invalid_argument("Invalid observer heading");
    // Scene motion is independent of settings revisions. Send a complete
    // pose set so an observer may skip frames or join after an impact.
    if (update.contains("objectMotion")) {
        view.set_display_objects(update.at("objectMotion"));
        if (same) {
            const auto& old = previous->object_motion();
            const auto& now = view.object_motion();
            if (now.revision < old.revision || now.revision-old.revision > frame-previous->frame)
                throw std::invalid_argument("Invalid object timeline");
            if (now.revision == old.revision) {
                if (old.objects.size() != now.objects.size())
                    throw std::invalid_argument("Changed object membership");
                for (std::size_t i=0;i<now.objects.size();++i) {
                    const auto& a = old.objects[i];
                    const auto& b = now.objects[i];
                    if (a.index != b.index || a.position.x != b.position.x || a.position.z != b.position.z ||
                        (a.latched != b.latched && (b.latched || previous->frame == frame)))
                        throw std::invalid_argument("Changed object without an impact");
                }
            }
        }
    } else if (view.tracks_objects() || (same && previous->object_motion().revision)) {
        throw std::invalid_argument("Missing observer object positions");
    }
    view.last_step.pose = view.pose;
    view.last_step.signed_distance = number(update,"distance",-25,25);
    view.last_step.contact_limited = update.at("contactLimited").get<bool>();
    double duty = number(update,"duty",-1,1);
    view.input = {duty>0,duty<0,number(update,"steering",-1,1),std::abs(duty)};
    view.set_display_motion(number(update,"speed",-10000,10000),view.input,
                            number(update,"lagMs",0,5000),number(update,"motorSpeed",-10000,10000));
    return view;
}
}
