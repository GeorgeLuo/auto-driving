#include "lab/recording.hpp"
#include <cmath>
#include <stdexcept>
#include <utility>

namespace sim::lab {
Recording::Recording(std::filesystem::path path, const World& initial, CameraBudget budget,
                     std::unique_ptr<Renderer> renderer)
    : path_(std::move(path)), assets_(initial.assets), budget_(budget), renderer_(std::move(renderer)) {
    if (initial.frame || !renderer_) throw std::invalid_argument("Start a player recording at spawn");
    options_.image = budget.image;
    options_.capture = budget.report();
    const auto fps = initial.configuration.fps;
    options_.stride = size_t(std::ceil(fps*budget.slots/budget.requested_hz));
    options_.capture["sampleHz"] = fps/options_.stride;
    options_.capture["clock"] = "simulation";
    if (std::filesystem::exists(path_)) throw std::invalid_argument("Episode already exists");
    worker_ = std::thread(&Recording::run,this);
}

Recording::~Recording() {
    stop();
    if (worker_.joinable()) worker_.join();
}

void Recording::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_one();
}

void Recording::finish(const Tape& tape) {
    // The drive may continue while export drains. Freeze its exact prefix.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) throw std::logic_error("Already finished recording");
        if (tape.size()) tape_ = tape;
    }
    stop();
}

bool Recording::full(uint64_t frame) const {
    // Reserve headroom for in-flight images within the trial format limits.
    return frame >= 20000 || frame >= 4096*options_.stride || bytes_ >= 128*1024*1024;
}

bool Recording::sample(const World& world, const char* view) {
    if (done_ || full(world.frame)) return false;
    if (world.frame % options_.stride) return true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) throw std::logic_error("Recording already closed");
        waiting_ = queue_.size() >= 2;
        if (waiting_) return false;
        queue_.push_back({world,view});
    }
    ready_.notify_one();
    return true;
}

void Recording::join() {
    if (worker_.joinable()) worker_.join();
    if (failure_) std::rethrow_exception(failure_);
}

void Recording::run() {
    try {
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock,[&]{ return stopping_ || !queue_.empty(); });
            if (queue_.empty()) break;
            auto job = std::move(queue_.front());
            queue_.pop_front();
            lock.unlock();
            if (job.world.frame != samples_.size()*options_.stride)
                throw std::runtime_error("Non-contiguous live camera samples");
            auto source = uint64_t(std::llround(job.world.simulation_time*1e6));
            auto jpeg = render_jpeg(job.world,*renderer_,options_.image);
            bytes_ += jpeg.size();
            samples_.push_back({std::move(jpeg),{{"sourceTimeUs",source},
                {"availableTimeUs",source+budget_.latency_us()},{"playerView",job.view}}});
        }
        if (tape_) {
            options_.recorded_jpeg = [this](size_t i) {
                return std::move(samples_.at(i/options_.stride).jpeg);
            };
            options_.sample_metadata = [this](size_t i) { return samples_.at(i/options_.stride).metadata; };
            export_episode(*tape_,path_,assets_,*renderer_,options_);
        }
    } catch (...) {
        failure_ = std::current_exception();
    }
    done_ = true;
}
}
