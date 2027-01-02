#pragma once
#include "lab/comparison.hpp"
#include <atomic>
#include <exception>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace sim::lab {
// Replays the tapes of a comparison in the background. Finished cases are
// ready for use while the others are still being checked.
class CaseChecker {
public:
    struct Checked { std::size_t index; PolicyCase entry; };
    CaseChecker(const PolicyRuns& plan, std::filesystem::path directory, std::shared_ptr<const AssetCatalog> assets);
    ~CaseChecker(); // gives up on the current replay between two steps
    void prefer(std::size_t index); // next in line, if it is still waiting
    std::vector<Checked> take();    // what has been finished since the last call
private:
    PolicyRuns plan_;
    std::filesystem::path directory_;
    std::shared_ptr<const AssetCatalog> assets_;
    std::mutex mutex_;
    std::optional<std::size_t> preferred_;
    std::vector<Checked> finished_;
    std::exception_ptr failure_;
    std::atomic_bool stop_{false};
    std::thread thread_;
    void run();
};
}
