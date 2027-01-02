#pragma once
#include "sensor/profile.hpp"
#include "server/world.hpp"
#include <atomic>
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
    uint64_t available_us = 0;

    std::string epoch, scenario;
    uint64_t revision;
    double seconds;
    VehiclePose pose;
    CameraPose camera;
    Rendering rendering = Rendering::standard; // front camera only
    double jpeg_quality = 0; // zero for an uncompressed preview

    uint64_t object_revision = 0; // actual scene in this picture, independent of settings

    bool matches(const World& world, View angle, int width, int height) const {
        return world.configuration.map == map && world.epoch == epoch && world.revision == revision &&
               view == angle && size.width == width && size.height == height;
    }
};

// The UI owns the display. A single background producer can render one scene
// while a newer pose replaces the pending one. No work queue can grow.
class Views {
public:
    explicit Views(std::unique_ptr<Renderer> renderer);
    ~Views();
    // PiCar and tape front views show the decoded JPEG that a policy sees.
    // A live Standard preview can skip the codec.
    void request(const World& world, View view, int width, int height = 0, uint64_t available_us = 0,
                 Rendering rendering = Rendering::standard, double quality = .8, bool tape_camera = false);
    // Changing the source may cancel a slow render. Advancing simulation
    // steps never cancels it, even if the producer is slower than the car.
    void discard();
    std::optional<CameraFrame> take();
private:
    struct Job {
        CameraFrame frame;
        double radius, steering, lift, pitch;
        bool reverse;
        std::shared_ptr<const CameraSampler> sampler;
        Exposure exposure;
    };

    std::unique_ptr<Renderer> renderer_;
    const CameraSampler observer_{{0, .12}};
    std::mutex mutex_;
    std::condition_variable ready_;
    std::optional<Job> pending_;
    std::optional<CameraFrame> complete_;
    std::exception_ptr failure_;
    std::atomic_bool obsolete_{false};
    bool stopping_ = false;
    std::thread thread_;

    void run();
    std::optional<CameraFrame> render(Job job) const;
};
}
