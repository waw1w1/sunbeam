/**
 * @file src/capture_pool.h
 * @brief Bounded capture-thread image reuse and idle reclamation.
 */
#pragma once

// standard includes
#include <array>
#include <chrono>
#include <memory>

namespace platf {
  struct img_t;
}

namespace video {
  /** @brief Keep up to twelve images, never recycling a texture held by any consumer. */
  class capture_pool_t {
    using clock = std::chrono::steady_clock;  ///< Monotonic retirement clock.

    /** @brief An unallocated slot costs no GPU memory. */
    struct slot_t {
      std::shared_ptr<platf::img_t> image;  ///< Sole ownership indicates availability.
      clock::time_point used {};  ///< Last use on the capture thread.
    };

    std::array<slot_t, 12> slots {};  ///< Same concurrency ceiling as the original capture pool.
    clock::time_point next_trim {};  ///< Avoid walking the pool twice on every frame.

  public:
    /**
     * @brief Retire only idle, exclusively held slots, including when capture has timed out.
     *
     * @param now Time used to measure slot inactivity.
     */
    void trim(clock::time_point now) {
      if (now < next_trim) {
        return;
      }
      next_trim = now + std::chrono::milliseconds(250);
      for (auto &slot : slots) {
        if (slot.image.use_count() == 1 && now - slot.used >= std::chrono::seconds(1)) {
          slot.image.reset();
        }
      }
    }

    /**
     * @brief Prefer a hot image over allocating one. A null slot pointer indicates backpressure.
     *
     * @param now Capture time recorded for the selected slot.
     * @return An available image slot, or null while all slots are in use.
     */
    std::shared_ptr<platf::img_t> *acquire(clock::time_point now) {
      slot_t *best = nullptr;
      for (auto &slot : slots) {
        if (slot.image.use_count() == 1) {
          if (!best || !best->image || slot.used > best->used) {
            best = &slot;
          }
        } else if (!best && !slot.image) {
          best = &slot;
        }
      }
      if (!best) {
        return nullptr;
      }
      best->used = now;
      trim(now);
      return &best->image;
    }
  };
}  // namespace video
