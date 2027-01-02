#include "lab/case_checker.hpp"
#include <utility>

namespace sim::lab {
CaseChecker::CaseChecker(const PolicyRuns& plan, std::filesystem::path directory, std::shared_ptr<const AssetCatalog> assets)
    : plan_(plan), directory_(std::move(directory)), assets_(std::move(assets)), thread_(&CaseChecker::run,this) {}

CaseChecker::~CaseChecker() {
    stop_ = true;
    thread_.join();
}

void CaseChecker::prefer(std::size_t index) {
    std::lock_guard<std::mutex> guard(mutex_);
    preferred_ = index;
}

std::vector<CaseChecker::Checked> CaseChecker::take() {
    std::lock_guard<std::mutex> guard(mutex_);
    if (failure_) std::rethrow_exception(failure_);
    return std::exchange(finished_,{});
}

void CaseChecker::run() {
    try {
        std::vector<bool> begun(plan_.cases.size());
        std::size_t next = 0;
        while (!stop_) {
            while (next < begun.size() && begun[next]) ++next;
            if (next == begun.size()) return;
            auto index = next;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                if (preferred_ && !begun.at(*preferred_)) index = *preferred_;
                preferred_.reset();
            }
            begun[index] = true;
            auto entry = std::move(plan_.cases[index]);
            check_policy_case(plan_,entry,directory_,assets_,&stop_);
            std::lock_guard<std::mutex> guard(mutex_);
            finished_.push_back({index,std::move(entry)});
        }
    } catch (const Stopped&) {
    } catch (...) {
        std::lock_guard<std::mutex> guard(mutex_);
        failure_ = std::current_exception();
    }
}
}
