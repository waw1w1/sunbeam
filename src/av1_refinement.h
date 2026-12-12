/**
 * @file src/av1_refinement.h
 * @brief Decide when a post-motion AV1 picture is stable enough to underlay a desktop drawing.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <cstdint>

// local includes
#include "video_idle.h"

namespace video {
  /** @brief Conservative post-motion check using statistics already returned by the AV1 encoder. */
  class av1_refinement_t {
  public:
    /**
     * @brief Record a real video output. Never substitute an overlay for evidence of convergence.
     * @param change Scope of the input change for this picture.
     * @param recovery Whether this output starts or repairs a prediction chain.
     * @param settled Whether the regular detail passes have already completed.
     * @param qp Encoder-reported average AV1 quantizer.
     * @param satd Encoder-reported sum of absolute transformed differences.
     */
    void observe(change_e change, bool recovery, bool settled, std::uint32_t qp, std::uint32_t satd) {
      if (recovery || change == change_e::unknown || !qp || qp > 255 || !satd) {
        *this = {};
        return;
      }
      if (change == change_e::full) {
        tracking = primed;
        age = 0;
      }
      primed |= settled;
      if (tracking && age < maximum) {
        samples[age % samples.size()] = {qp, satd};
        ++age;
      }
    }

    /**
     * @brief Retain startup and recovery passes, and evaluate only subsequent scene changes.
     * @param ordinary Whether the normal saver would still refine this picture.
     * @return True while a partial update could freeze a visibly unfinished video base.
     */
    bool refining(bool ordinary) const {
      if (!tracking || age < 30 || age >= maximum) {
        return ordinary;
      }
      const auto &latest = samples[(age - 1) % samples.size()];
      const auto &oldest = samples[age % samples.size()];
      if (!ordinary) {
        // A page of newly exposed text can still be sharpening after 60 frames.
        return latest.qp > 38 && std::uint64_t(latest.satd) * 200 < std::uint64_t(oldest.satd) * 199;
      }
      // Accept an already sharp translated page only after an entire window with
      // low, stable quantization and at most one percent variation in residual cost.
      auto low = latest, high = latest;
      for (const auto &s : samples) {
        low.qp = std::min(low.qp, s.qp);
        high.qp = std::max(high.qp, s.qp);
        low.satd = std::min(low.satd, s.satd);
        high.satd = std::max(high.satd, s.satd);
      }
      return high.qp > 38 || high.qp - low.qp > 1 || std::uint64_t(high.satd - low.satd) * 100 > low.satd;
    }

  private:
    static constexpr unsigned maximum = 144;  ///< Bound extra detail work even if statistics keep fluctuating.

    /** @brief Two existing bitstream measurements for the same encoded picture. */
    struct sample_t {
      std::uint32_t qp, satd;  ///< Average AV1 quantizer and residual cost.
    };

    std::array<sample_t, 12> samples {};  ///< Most recent post-motion measurements.
    unsigned age = 0;  ///< Encoded pictures since the last broad change.
    bool primed = false, tracking = false;  ///< Require a fully settled desktop before adapting.
  };
}  // namespace video
