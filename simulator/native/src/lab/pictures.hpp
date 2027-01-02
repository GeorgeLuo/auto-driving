#pragma once
#include "lab/floor_plan.hpp"
#include "lab/layout.hpp"
#include "render/renderer.hpp"
#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace sim::lab {
// The whole room with some space around it.
PlanView room_view(const Map& map, ImageSize size);

// The map from straight above with its own materials. North is up, and the
// scale is the same everywhere. It leaves out what hangs above a car, and the
// shadows, which would hide other objects. Nothing comes back if the picture
// became obsolete on the way.
std::optional<DecodedImage> plan_picture(const Renderer& renderer, const Map& map, PlanView view, ImageSize size,
                                         const std::atomic_bool& obsolete);

// The same for a file, with a grid in map units, the outline of every solid,
// names and the car at its start. Solids at the height of the car are bright.
DecodedImage labelled_plan(const Renderer& renderer, const Configuration& configuration, int width);

// One object of the catalog by itself.
std::optional<DecodedImage> object_picture(const Renderer& renderer, const AssetCatalog& assets, const std::string& name,
                                           ImageSize size, const std::atomic_bool& obsolete);

// A material of the catalog on a piece of floor, 1.2 U wide.
std::optional<DecodedImage> material_picture(const Renderer& renderer, const AssetCatalog& assets, const std::string& name,
                                             ImageSize size, const std::atomic_bool& obsolete);

// Makes pictures for a list of names in the background, in its order.
class PictureList {
public:
    using Make = std::function<std::optional<DecodedImage>(const std::string& name, const std::atomic_bool& stop)>;
    PictureList(std::vector<std::string> names, Make make);
    PictureList(const PictureList&) = delete;
    PictureList& operator=(const PictureList&) = delete;
    ~PictureList(); // gives up on the rest
    std::vector<std::pair<std::string,DecodedImage>> take(); // finished since the last call
    bool busy() const;
private:
    mutable std::mutex mutex_;
    std::vector<std::pair<std::string,DecodedImage>> finished_;
    bool working_ = true;
    std::atomic_bool stop_{false};
    std::thread thread_;
};

// Does the newest request on a thread of its own. An older one that has not
// begun is dropped. One in progress goes on, so that a steady stream of
// requests still brings results, unless a new one asks to abandon it.
template<class Request, class Result>
class Newest {
public:
    using Work = std::function<std::optional<Result>(const Request&, const std::atomic_bool& obsolete)>;
    explicit Newest(Work work) : work_(std::move(work)), thread_(&Newest::run,this) {}
    Newest(const Newest&) = delete;
    Newest& operator=(const Newest&) = delete;
    ~Newest() {
        {
            std::lock_guard<std::mutex> guard(mutex_);
            stopping_ = obsolete_ = true;
        }
        ready_.notify_one();
        thread_.join();
    }

    void request(Request request, bool abandon = false) {
        {
            std::lock_guard<std::mutex> guard(mutex_);
            pending_ = std::move(request);
            if (abandon) obsolete_ = true;
        }
        ready_.notify_one();
    }
    std::optional<Result> take() {
        std::lock_guard<std::mutex> guard(mutex_);
        if (failure_) std::rethrow_exception(failure_);
        return std::exchange(finished_,std::nullopt);
    }
    bool busy() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return pending_ || working_ || finished_;
    }

private:
    Work work_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::optional<Request> pending_;
    std::optional<Result> finished_;
    std::exception_ptr failure_;
    std::atomic_bool obsolete_{false};
    bool stopping_ = false, working_ = false;
    std::thread thread_;

    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (true) {
            ready_.wait(lock,[&] { return pending_ || stopping_; });
            if (stopping_) return;
            const auto request = std::exchange(pending_,std::nullopt);
            obsolete_ = false;
            working_ = true;
            lock.unlock();
            std::optional<Result> result;
            std::exception_ptr failure;
            try { result = work_(*request,obsolete_); }
            catch (...) { failure = std::current_exception(); }
            lock.lock();
            working_ = false;
            if (failure) failure_ = failure;
            if (result) finished_ = std::move(result);
        }
    }
};
}
