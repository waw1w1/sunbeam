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
    /**
     * @brief Submit a keyboard-page usage. A failure requires teardown before fallback.
     *
     * @param usage USB keyboard usage code.
     * @param pressed True for key down, false for key up.
     * @return True if the driver accepted the report.
     */
    virtual bool submit(std::uint16_t usage, bool pressed) = 0;
    /**
     * @brief Submit a single relative report, including signed whole wheel detents.
     *
     * @param x Horizontal movement in device counts.
     * @param y Vertical movement in device counts.
     * @param wheel Vertical wheel detents.
     * @param pan Horizontal wheel detents.
     * @return True if the driver accepted the report.
     */
    virtual bool relative(std::int16_t x, std::int16_t y, std::int8_t wheel, std::int8_t pan) = 0;
    /**
     * @brief Submit a button in HID order.
     *
     * @param id HID button identifier.
     * @param pressed True for a press, false for a release.
     * @return True if the driver accepted the report.
     */
    virtual bool button(std::uint8_t id, bool pressed) = 0;
    /**
     * @brief Return the bound primary display size, or zero when absolute input is unsupported.
     *
     * @return Bound width and height in pixels, or zero dimensions if unavailable.
     */
    virtual std::pair<int, int> primary_size() const = 0;
    /**
     * @brief Submit coordinates normalized to the driver's primary display.
     *
     * @param x Horizontal coordinate from 0 to 65535.
     * @param y Vertical coordinate from 0 to 65535.
     * @return True if the driver accepted the report.
     */
    virtual bool absolute(std::uint16_t x, std::uint16_t y) = 0;
    /**
     * @brief Preserve large deltas by splitting at the signed report limits.
     *
     * @param x Horizontal movement in device counts.
     * @param y Vertical movement in device counts.
     * @return True if all relative reports were accepted.
     */
    bool move(int x, int y);
    /**
     * @brief Convert Win32 scroll units to whole notches, retaining each axis independently.
     *
     * @param distance Signed scroll distance in Windows wheel units.
     * @param horizontal Whether to use the horizontal wheel.
     * @return True if all whole detents were submitted.
     */
    bool scroll(int distance, bool horizontal);

    /** @brief Discard partial wheel notches when stream input state is released. */
    void reset_scroll() {
      vertical_remainder = horizontal_remainder = 0;
    }

    /**
     * @brief Return no result when the viewport cannot safely use primary-screen coordinates.
     *
     * @param x Horizontal position in viewport pixels.
     * @param y Vertical position in viewport pixels.
     * @param width Viewport width in pixels.
     * @param height Viewport height in pixels.
     * @return Submission result, or no value if primary-screen mapping is unsafe.
     */
    std::optional<bool> position(float x, float y, int width, int height);

  private:
    int vertical_remainder = 0;  ///< Unreported vertical scroll units.
    int horizontal_remainder = 0;  ///< Unreported horizontal scroll units.
  };

  /**
   * @brief Open the composite input device or return null when unavailable.
   *
   * @return Shared device handle, or null when the driver is unavailable.
   */
  std::shared_ptr<vhf_input> open_vhf_input();

  /**
   * @brief Convert a normalized Moonlight virtual key to USB page 7, returning zero for fallback.
   *
   * @param key Windows virtual key code.
   * @param extended Whether the extended-key flag was set.
   * @return USB keyboard usage, or zero for an unmapped key.
   */
  std::uint16_t keyboard_usage(std::uint16_t key, bool extended);
}  // namespace platf::virtualhid
