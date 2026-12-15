/**
 * @file src/av1_refinement.h
 * @brief Decide when a post-motion AV1 picture is stable enough to underlay a desktop drawing.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

// local includes
#include "video_idle.h"

namespace video {
  /** @brief Learn whether small edits recur between sharp motion pictures at a sustainable cost. */
  class av1_cadence_t {
  public:
    /**
     * @brief Use the actual image size and per-picture share of the capped encoder target.
     *
     * @param pixels Number of pixels per picture.
     * @param bytes Target compressed bytes per picture.
     */
    av1_cadence_t(std::uint32_t pixels, std::uint32_t bytes):
        pixels(pixels),
        bytes(bytes) {}

    /**
     * @brief Require real full-rate pairs first. No estimates from an isolated change or a fresh IDR.
     *
     * @return True if recent motion and detail samples justify an interleaved drawing.
     */
    bool ready() const {
      return warm >= 60 && pairs >= 4 && motion && !following;
    }

    /** @brief A drawing can replace exactly one intermediate picture. */
    void drawing() {
      motion = 0;
      following = true;
    }

    /**
     * @brief Only the next ordinary picture may use the unused part of a drawing's slot.
     *
     * @return True until a video picture follows the drawing.
     */
    bool after_drawing() const {
      return following;
    }

    /**
     * @brief Use actual pixels, independent of how scattered the dirty tiles are.
     *
     * @param changed Number of changed source pixels.
     * @return True for motion within the range used to learn cadence.
     */
    bool moving(std::uint32_t changed) const {
      return changed && changed >= pixels / 100 && changed <= pixels / 4;
    }

    /**
     * @brief Learn from actual non-key video outputs and stop on excess cost or unfinished detail.
     *
     * @param change Classification of the current input.
     * @param changed Number of changed pixels.
     * @param qp Average picture quantizer.
     * @param satd Encoder estimate of residual complexity.
     * @param size Compressed picture size in bytes.
     */
    void observe(change_e change, std::uint32_t changed, std::uint32_t qp, std::uint32_t satd, std::size_t size) {
      const bool spaced = following;
      following = false;
      if (!qp || !satd || !size || change == change_e::unknown) {
        warm = pairs = motion = pair_bytes = 0;
        return;
      }
      warm = std::min(60u, warm + 1);
      // A spike disarms mixing until another run of full-rate pairs. It
      // does not invalidate the encoder's original warm-up like an IDR.
      if ((spaced && size + 1024 >= pair_bytes) || qp > 60 || satd > pixels || size > bytes || changed > pixels / 4) {
        pairs = motion = pair_bytes = 0;
        return;
      }
      const bool sharp = qp <= 52 && size <= bytes * (spaced ? 9ull : 8ull) / 10;
      if (sharp && moving(changed)) {
        if (spaced) {
          // The last real motion output stayed sharp and below its measured
          // pair cost. Count that success as well as the full-rate observations.
          pairs = std::min(12u, pairs + 1);
        } else if (motion && pairs && run >= 4) {
          --pairs;
        }
        // A desktop animation can advance several times per small edit.
        // Keep the measured pairs across short runs, then age them out.
        run = motion ? std::min(4u, run + 1) : 1;
        motion = static_cast<std::uint32_t>(size);
      } else if (sharp && motion && changed && changed <= pixels / 1024 && size > bytes / 3 && size * 5 > motion * 3ull && size > 2048) {
        // Do not replace cheap repeat pictures, such as scrolling text. Learn
        // a conservative pair budget before any assisted motion submission.
        const auto cost = motion + static_cast<std::uint32_t>(size);
        pair_bytes = pair_bytes ? static_cast<std::uint32_t>((pair_bytes * 7ull + cost) / 8) : cost;
        pairs = std::min(12u, pairs + 1);
        motion = 0;
      } else {
        pairs = pairs > 2 ? pairs - 2 : 0;
        motion = 0;
        if (!pairs) {
          pair_bytes = 0;
        }
      }
    }

  private:
    const std::uint32_t pixels, bytes;  ///< Desktop area and nominal encoded bytes per capture.
    unsigned warm = 0, pairs = 0;  ///< Non-key pictures and observed sharp motion/edit pairs.
    unsigned run = 0;  ///< Consecutive sharp motion pictures, valid only while motion is nonzero.
    std::uint32_t motion = 0, pair_bytes = 0;  ///< Last broad picture and observed two-picture cost.
    bool following = false;  ///< Set between the drawing and its mandatory successor.
  };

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
