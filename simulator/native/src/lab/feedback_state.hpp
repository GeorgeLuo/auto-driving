#pragma once
#include "lab/drive.hpp"
#include <filesystem>

namespace sim::lab {
// Local runs store the executed A prefix in tape.json, including when displaying B.
// Watch reports contain only the observation and cannot be replayed.
Json save_feedback_state(const std::filesystem::path& dir, const World& displayed,
                         const Drive* drive, bool alternate, bool remote);
Json verify_feedback_state(const std::filesystem::path& dir, const Json& state,
                           std::shared_ptr<const AssetCatalog> assets,
                           const Drive::TickObserver& check_tick = {});
}
