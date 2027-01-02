#pragma once
#include "lab/trial.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace sim::lab {
// Pre-step camera acquisition for human drives. At most two unrendered
// exposures can wait. Backpressure leaves the SDL event loop responsive and
// holds the simulation clock, preserving a regular sampling grid.
class Recording {
public:
    Recording(std::filesystem::path path, const World& initial, CameraBudget budget,
              std::unique_ptr<Renderer> renderer);
    ~Recording();
    bool sample(const World& before, const char* view);
    void finish(const Tape& tape);
    bool done() const { return done_; }
    bool full(uint64_t frame) const;
    bool waiting() const { return waiting_; }
    const std::filesystem::path& path() const { return path_; }
    void join();
private:
    struct Job { World world; std::string view; };
    struct Sample { std::vector<unsigned char> jpeg; Json metadata; };
    std::filesystem::path path_;
    std::shared_ptr<const AssetCatalog> assets_;
    CameraBudget budget_;
    std::unique_ptr<Renderer> renderer_;
    EpisodeOptions options_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Job> queue_;
    std::optional<Tape> tape_;
    std::vector<Sample> samples_;
    std::atomic<size_t> bytes_{0};
    std::atomic<bool> done_{false};
    bool stopping_ = false, waiting_ = false;
    std::exception_ptr failure_;
    std::thread worker_;

    void run();
    void stop();
};
}
