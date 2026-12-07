/**
 * @file src/nvenc/stage_times.h
 * @brief Aggregate wall-clock time spent in three consecutive video stages.
 */
#pragma once

// standard includes
#include <array>
#include <chrono>
#include <optional>

namespace nvenc {
  /** @brief Per-session averages, emitted only for complete five-second windows. */
  class stage_times {
  public:
    using clock = std::chrono::steady_clock;  ///< Monotonic timing source.

    /**
     * @brief Add a completed frame and return milliseconds per stage when due.
     * @param points Timestamps delimiting the three stages in execution order.
     * @return Averages for this window, or no value while collecting samples.
     */
    std::optional<std::array<double, 3>> record(const std::array<clock::time_point, 4> &points) {
      if (!frames) {
        start = points.front();
      }
      ++frames;
      for (size_t i = 0; i < totals.size(); ++i) {
        totals[i] += std::chrono::duration<double, std::milli>(points[i + 1] - points[i]).count();
      }
      if (points.back() - start < std::chrono::seconds(5)) {
        return std::nullopt;
      }
      auto averages = totals;
      for (auto &value : averages) {
        value /= frames;
      }
      *this = {};
      return averages;
    }

  private:
    clock::time_point start {};  ///< First frame in this window.
    unsigned frames = 0;  ///< Completed frames in this window.
    std::array<double, 3> totals {};  ///< Accumulated milliseconds per stage.
  };
}  // namespace nvenc
