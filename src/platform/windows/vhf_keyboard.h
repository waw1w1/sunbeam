/**
 * @file src/platform/windows/vhf_keyboard.h
 * @brief Windows VHF keyboard and mouse interface independent of the driver ABI.
 */
#pragma once

// standard includes
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace platf::virtualhid {
  /** @brief A serialized, owned VHF keyboard and mouse connection. */
  struct vhf_input {
    /** @brief Release the device and all held keys. */
    virtual ~vhf_input() = default;
    /** @brief Submit a keyboard-page usage. A failure requires teardown before fallback. */
    virtual bool submit(std::uint16_t usage, bool pressed) = 0;
    /** @brief Submit a single relative report, including signed whole wheel detents. */
    virtual bool relative(std::int16_t x, std::int16_t y, std::int8_t wheel, std::int8_t pan) = 0;
    /** @brief Submit a button in HID order. */
    virtual bool button(std::uint8_t id, bool pressed) = 0;
    /** @brief Return the bound primary display size, or zero when absolute input is unsupported. */
    virtual std::pair<int, int> primary_size() const = 0;
    /** @brief Submit coordinates normalized to the driver's primary display. */
    virtual bool absolute(std::uint16_t x, std::uint16_t y) = 0;
    /** @brief Preserve large deltas by splitting at the signed report limits. */
    bool move(int x, int y);
    /** @brief Convert Win32 scroll units to whole notches, retaining each axis independently. */
    bool scroll(int distance, bool horizontal);

    /** @brief Discard partial wheel notches when stream input state is released. */
    void reset_scroll() {
      vertical_remainder = horizontal_remainder = 0;
    }

    /** @brief Return no result when the viewport cannot safely use primary-screen coordinates. */
    std::optional<bool> position(float x, float y, int width, int height);

  private:
    int vertical_remainder = 0;  ///< Unreported vertical scroll units.
    int horizontal_remainder = 0;  ///< Unreported horizontal scroll units.
  };

  /** @brief Open the composite input device or return null when unavailable. */
  std::shared_ptr<vhf_input> open_vhf_input();

  /** @brief Convert a normalized Moonlight virtual key to USB page 7, returning zero for fallback. */
  std::uint16_t keyboard_usage(std::uint16_t key, bool extended);
}  // namespace platf::virtualhid
