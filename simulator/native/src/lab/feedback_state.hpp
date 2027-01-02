#pragma once
#include "lab/drive.hpp"
#include <array>
#include <cstddef>
#include <filesystem>

namespace sim::lab {
// Local runs store the executed A prefix in tape.json, including when displaying B.
// Watch reports contain only the observation and cannot be replayed.
Json save_feedback_state(const std::filesystem::path& dir, const World& displayed,
                         const Drive* drive, bool alternate, bool remote);
// Two retained drives of a comparison at one position. Either side can be
// missing. Both complete tapes go into left.json and right.json, so that the
// report can be checked and continued without the comparison.
Json save_pair_state(const std::filesystem::path& dir, const std::array<const Tape*,2>& tapes,
                     const std::array<const World*,2>& worlds, std::size_t steps, std::size_t delay, std::size_t position);
Json verify_feedback_state(const std::filesystem::path& dir, const Json& state,
                           std::shared_ptr<const AssetCatalog> assets,
                           const Drive::TickObserver& check_tick = {});
}
