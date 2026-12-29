#pragma once
#include "server/world.hpp"
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>

namespace sim::lab {
enum class View { front, follow, overhead, rear, preview };

struct CameraFrame {
    std::shared_ptr<const Map> map;
    uint64_t step;
    View view;
    ImageSize size;
    std::vector<unsigned char> rgb;

    bool matches(const World& world, View angle) const {
        return world.configuration.map == map && view == angle;
    }
};

// The UI owns the display. A single background producer can render one scene
// while a newer pose replaces the pending one. No work queue can grow.
class Views {
public:
    explicit Views(std::unique_ptr<Renderer> renderer);
    ~Views();
    void request(const World& world, View view, int width);
    std::optional<CameraFrame> take();
private:
    struct Job {
        CameraFrame frame;
        CameraPose camera;
        VehiclePose pose;
        double radius, steering, lift, pitch;
        bool reverse;
        std::shared_ptr<const CameraSampler> sampler;
    };

    std::unique_ptr<Renderer> renderer_;
    const CameraSampler observer_{{0, .12}};
    std::mutex mutex_;
    std::condition_variable ready_;
    std::optional<Job> pending_;
    std::optional<CameraFrame> complete_;
    std::exception_ptr failure_;
    bool stopping_ = false;
    std::thread thread_;

    void run();
    CameraFrame render(Job job) const;
};
}
