// Two retained drives on one clock: what each policy had received, what the car
// was told, the state at any step, and which cases are worth a look.
#include "lab/case_checker.hpp"
#include "lab/comparison_report.hpp"
#include "lab/drive_pair.hpp"
#include "lab/drive_states.hpp"
#include "policy_runs.hpp"
#include "scene/asset_loader.hpp"
#include "server/renderers.hpp"
#include <iostream>
#include <random>
#include <set>
#include <stdexcept>
#include <thread>

namespace {
using namespace policy_runs;

void check(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

bool same(const std::optional<Input>& a, const std::optional<Input>& b) {
    return a.has_value() == b.has_value() && (!a || same_command(*a,*b));
}

// Keep the books like the client does: an image, then the action from before
// for the length of the delay, then the new one. A policy that fails has one
// more image than actions.
void moments(const Json& scene, const Assets& assets) {
    struct Row { std::optional<std::size_t> image, source; std::optional<Input> command; };
    for (const auto& [steps,delay] : {std::pair{1,0},{4,0},{4,1},{4,3},{7,2},{30,12}})
        for (const bool failed : {false,true}) {
            World world(scene,assets);
            Tape tape(scene,{80,60,.8},true);
            std::vector<Row> rows;
            Input held{false,false,0,0};
            std::optional<std::size_t> source;
            const std::size_t decisions = 5;
            for (std::size_t decision=0;decision<decisions+failed;++decision) {
                tape.record_exposure();
                if (decision == decisions) break;
                for (int i=0;i<steps;++i) {
                    if (i == delay) {
                        held = {true,false,.1*double(decision+1),.5};
                        source = decision;
                    }
                    rows.push_back({decision,source,held});
                    world.input = held;
                    world.step();
                    tape.append(world);
                }
            }
            rows.push_back({failed ? decisions : decisions-1,std::nullopt,std::nullopt}); // the end
            const auto label = " with "+std::to_string(steps)+" steps and a delay of "+std::to_string(delay);
            for (std::size_t state=0;state<rows.size()+3;++state) {
                const auto at = std::min(state,rows.size()-1);
                const auto& row = rows[at];
                const auto moment = moment_at(tape,std::size_t(steps),std::size_t(delay),state);
                check(moment.state == at && moment.image == row.image && moment.source == row.source && same(moment.command,row.command) &&
                      same(moment.previous,at ? rows[at-1].command : std::nullopt),"State "+std::to_string(state)+label);
                check(moment.waiting() == (row.command && row.source != row.image),"Delay at state "+std::to_string(state)+label);
            }
        }
    const auto nothing = moment_at(Tape(scene,{80,60,.8},true),4,1,0);
    check(!nothing.image && !nothing.source && !nothing.command && !nothing.previous && !nothing.waiting(),"A drive without any image");
}

void words() {
    const Input a{true,false,.1234567,.6}, b{true,false,.1234568,.6}, back{false,true,-.25,.5};
    check(command_text(a) == "L 0.12  0.60 fwd" && command_text(back) == "R 0.25  0.50 rev" && command_text({false,false,0,0}) == "0.00  0.00 none" &&
          steering_text(-.001) == "0.00","Command texts");
    const int digits = telling_digits(a,b);
    const Input tiny{true,false,1e-21,.6}, zero{true,false,0,.6};
    check(command_text(tiny,telling_digits(tiny,zero)) != command_text(zero,telling_digits(tiny,zero)),
          "Very small differences need significant digits");
    check(telling_digits(a,a) == 2 && digits == 7 && command_text(a,digits) != command_text(b,digits),"Two commands that differ look the same");
}

void digests() {
    const auto of = [](const std::string& text) { return sha256({text.begin(),text.end()}); };
    check(of("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" &&
          of("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" &&
          of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" &&
          of(std::string(1000000,'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0","SHA-256 reference values");
}

// Any order of seeks gives the state of a plain replay, with motor and servo
// lag and with an object that the car has pushed.
void states(const fs::path& resources, const Assets& assets) {
    auto scene = read_json(resources/"maps/room-run6.json");
    scene.erase("tour");
    scene["fidelity"] = {{"driveModel","rc"},{"startupLagMs",80},{"objectMotion",true}};
    World plain(scene,assets);
    const World start(plain);
    Tape tape(scene,{80,60,.8},true);
    std::vector<Json> expected;
    std::vector<std::pair<double,double>> responses{{0,0}};
    const auto known = [](const World& world) {
        auto state = world.native_state();
        state.erase("frameIdentity"); // names the copy
        state.erase("settings");
        return state;
    };
    expected.push_back(known(plain));
    for (int i=0;i<700;++i) {
        plain.input = {i%300 < 200,i%300 >= 200,i < 200 ? 0 : std::sin(i*.03),.9}; // the backpack is straight ahead
        plain.step();
        tape.append(plain);
        expected.push_back(known(plain));
        responses.push_back({plain.applied_input().steering,plain.fidelity_state().applied_speed});
    }
    check(plain.object_motion().revision > 0,"The car must move something");
    DriveStates states(tape,start);
    check(states.known() == 0 && !states.advance(300) && states.known() == 300,"Partial first pass");
    try {
        states.at(301);
        throw std::logic_error("A state from beyond the first pass");
    } catch (const std::out_of_range&) {}
    check(known(states.at(300)) == expected[300] && states.advance(100000) && states.known() == 700,"Complete first pass");
    std::mt19937 random(5);
    for (int i=0;i<60;++i) {
        const auto at = std::size_t(random()%701);
        const auto state = known(states.at(at));
        if (state == expected[at]) continue;
        for (const auto& [key,value] : expected[at].items())
            check(state.at(key) == value,"State "+std::to_string(at)+" has another "+key+": "+state.at(key).dump().substr(0,300)+" for "+value.dump().substr(0,300));
    }
    for (std::size_t i=0;i<responses.size();++i) {
        const auto& response = states.responses().at(i);
        check(response.steering == float(responses[i].first) && response.speed == float(responses[i].second),"Response of the car at state "+std::to_string(i));
    }
}

void pairs(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,2,{"straight","around","twin"},3);
    made.start("room","room",{},room());
    const auto later = [](std::size_t i) { return i < 5 ? 0 : -.3; }; // reaches the crate a step earlier
    for (int repeat : {1,2}) {
        made.drive("room","straight",repeat,ahead);
        made.drive("room","around",repeat,later,repeat == 1 ? Comparison::decisions : 9);
        made.drive("room","twin",repeat,ahead);
    }
    const auto runs = made.read();
    const auto& entry = runs.cases[0];
    check(runs.delay == 3 && entry.series[0].result() && entry.series[1].ending == Ending::failed,"Drives with a delay: "+entry.series[0].runs[0].problem);
    const auto drive = [&](std::size_t policy, std::size_t run) { return &*entry.series[policy].runs[run].measured; };
    const DrivePair pair(drive(0,0),drive(1,0));
    // Decision 5 first differs. Its action starts three steps after its image.
    check(pair.differs() == 23u && pair.landing() == 23 && pair.shared() == 23 && pair.end() == 48,"First different command after the delay");
    const auto before = moment_at(drive(0,0)->tape,4,3,22), at = moment_at(drive(1,0)->tape,4,3,23);
    check(before.image == 5u && before.source == 4u && before.waiting() && at.image == 5u && at.source == 5u && at.previous->steering == 0 &&
          at.command->steering == -.3,"The delay holds the action of the image before");
    for (std::size_t state=0;state<=23;++state) check(pair.apart(state) == 0.,"The state before the first different command is common");
    check(*pair.apart(30) > 0 && !pair.apart(49),"Separation after the commands differ");
    const auto verified = comparison_document(runs).at("cases").at(0).at("pairedWithBaseline").at("twin");
    check(verified.at("firstDifferenceSeconds").is_null() && !DrivePair(drive(0,0),drive(2,0)).differs() &&
          DrivePair(drive(0,0),drive(2,0)).landing() == 0,"Identical drives");

    // The second drive of the same policy failed while it still did the same.
    const DrivePair repeats(drive(1,0),drive(1,1));
    check(!repeats.differs() && repeats.shared() == 36 && repeats.landing() == 36 && repeats.end() == 48 && !repeats.apart(37),"A drive that stopped early");
    check(shown_run(entry.series[1]) == 0u && different_run(entry.series[1]) == 1u && !different_run(entry.series[0]),"Which drives to show");

    std::set<std::size_t> touched;
    for (int side : {0,1})
        for (const auto state : pair.drive(side)->contacts) {
            touched.insert(state);
            check(pair.contact_begins(side,state) && !pair.contact_begins(side,state-1),"Where contact begins");
        }
    check(touched.size() > 1 && pair.next_contact(pair.end()) == *touched.begin(),"After the last contact comes the first");
    std::size_t at_contact = 0;
    for (const auto state : touched) check((at_contact = pair.next_contact(at_contact).value()) == state,"Contacts of both drives in turn");
    check(!DrivePair().next_contact(0),"Contact without a drive");
    const DrivePair alone(nullptr,drive(1,1));
    check(alone.end() == 36 && !alone.differs() && alone.landing() == 0 && !alone.apart(0) && DrivePair().end() == 0,"A missing side");
}

// The same commands with another digest: the pictures were not the same.
void repeated_images(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,2,{"straight"});
    made.start("room","room",{},room());
    for (int repeat : {1,2}) made.drive("room","straight",repeat,ahead);
    check(!different_run(made.read().cases[0].series[0]),"Repeats that agree");
    made.record["runs"][1]["digest"] = marker("other pictures");
    const auto runs = made.read();
    check(different_run(runs.cases[0].series[0]) == 1u && runs.cases[0].series[0].ending == Ending::different,"Repeats with other pictures");

    // Failed drives have no digest. One that got further did something else.
    Comparison failed(assets,renderer,3,{"straight"});
    failed.start("room","room",{},room());
    for (const auto& [repeat,decisions] : {std::pair{1,4},{2,4},{3,9}}) failed.drive("room","straight",repeat,ahead,std::size_t(decisions));
    check(different_run(failed.read().cases[0].series[0]) == 2u,"Repeats that failed at another step");
}

// The kind of a difference and its order come from the same pairs as the report.
void contrasts(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,1,{"straight","around"});
    const std::pair<const char*,Comparison::Steering> others[] = {
        {"same",ahead},{"slight",[](std::size_t i) { return i < 10 ? 0 : .05; }},{"wide",around},{"wider",[](std::size_t i) { return i < 6 ? 1. : 0; }},{"broken",ahead}};
    for (const auto& [name,steering] : others) {
        const auto id = std::string("room,way=")+name;
        made.start(id,"room",{{"way",name}},room());
        made.drive(id,"straight",1,ahead);
        made.drive(id,"around",1,steering,std::string(name) == "broken" ? 4 : Comparison::decisions);
    }
    const auto runs = made.read();
    const auto report = comparison_document(runs);
    std::vector<PairResult> results;
    for (const auto& entry : runs.cases) results.push_back(contrast(entry,0,1));
    const std::vector<Contrast> kinds{Contrast::same,Contrast::commands,Contrast::contact,Contrast::contact,Contrast::excluded};
    for (std::size_t i=0;i<results.size();++i) {
        check(results[i].kind == kinds[i],"Kind of difference for "+runs.cases[i].id);
        const auto& pair = report.at("cases").at(i).at("pairedWithBaseline").at("around");
        check(pair.is_null() ? results[i].kind == Contrast::excluded :
              (pair.at("firstDifferenceSeconds").is_null() ? !results[i].differs_at : std::abs(pair.at("firstDifferenceSeconds").get<double>()-*results[i].differs_at) < 1e-6) &&
              std::abs(pair.at("separation").at("max").get<double>()-results[i].apart) < 1e-6,"The list and the report disagree about "+runs.cases[i].id);
    }
    check(results[3].apart > results[2].apart && most_different(results) == std::vector<std::size_t>{3,2,1,4,0},"Most different first");
    check(contact_changes(runs,"room",0,1).at(0).find("with straight but not with around in 2 of 5 cases (way=wide/wider)") == 0,
          "Conditions: "+contact_changes(runs,"room",0,1).at(0));
}

// Cases arrive one by one with the same content as from the command line.
void background(const Assets& assets, const Camera& renderer) {
    Comparison made(assets,renderer,1,{"straight","around"});
    for (int i=0;i<6;++i) {
        const auto light = std::to_string(100+i);
        made.start("room,lux="+light,"room",{{"lux",light}},room(100+i));
        made.drive("room,lux="+light,"straight",1,ahead);
        made.drive("room,lux="+light,"around",1,around);
    }
    fs::remove(made.directory.path/"tapes/room,lux=104/around-1.json");
    const auto expected = made.read();
    const auto plan = read_policy_record(made.directory.path);
    check(plan.cases.size() == 6 && !plan.cases[0].series[0].runs[0].measured && !plan.cases[0].series[0].result() && !plan.cases[0].start,
          "The record alone must not count for anything");
    auto complete = plan;
    std::size_t taken = 0;
    {
        CaseChecker checker(plan,made.directory.path,assets);
        checker.prefer(5);
        for (int i=0;i<10000 && taken<6;++i) {
            for (auto& [index,entry] : checker.take()) {
                complete.cases[index] = std::move(entry);
                ++taken;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    check(taken == 6 && comparison_document(complete) == comparison_document(expected) && comparison_headline(complete) == comparison_headline(expected) &&
          complete.cases[4].series[1].ending == Ending::broken && complete.cases[4].series[0].result(),"Cases from the background");

    // The case that somebody waits for goes ahead of the line.
    made.write(with_drive(made,circle(assets,18000),4,1));
    std::vector<std::size_t> order;
    {
        CaseChecker checker(read_policy_record(made.directory.path),made.directory.path,assets);
        checker.prefer(3);
        for (int i=0;i<20000 && order.size()<4;++i) {
            for (const auto& [index,entry] : checker.take()) {
                check(entry.series[0].result(),"Case "+std::to_string(index)+": "+entry.series[0].runs[0].problem);
                order.push_back(index);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    check(order == std::vector<std::size_t>{0,3,1,2} || order == std::vector<std::size_t>{3,0,1,2},"The preferred case comes next");

    // Closing the window ends even an hour of replay at once.
    made.write(with_drive(made,circle(assets,Tape::max_steps),1,1));
    const auto hour = read_policy_record(made.directory.path);
    std::atomic_bool stop{true};
    auto entry = hour.cases[0];
    try {
        check_policy_case(hour,entry,made.directory.path,assets,&stop);
        throw std::logic_error("Ignored the request to stop");
    } catch (const Stopped&) {}
    check(!entry.series[0].runs[0].measured && entry.series[0].runs[0].problem.empty(),"An abandoned replay is no verdict");
}
}

int main(int argc, char** argv) {
    try {
        if (argc != 3) throw std::invalid_argument("Expected a map and the asset directory");
        const fs::path asset_directory = argv[2];
        const auto assets = std::make_shared<const AssetCatalog>(load_asset_catalog(asset_directory));
        const Camera renderer = make_renderer("software");
        moments(room(),assets);
        words();
        digests();
        states(asset_directory.parent_path(),assets);
        pairs(assets,renderer);
        repeated_images(assets,renderer);
        contrasts(assets,renderer);
        background(assets,renderer);
        std::cout << "Moments, states, pairs, contrasts and background checks agree\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
