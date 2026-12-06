/**
 * @file src/platform/windows/vhf_keyboard.cpp
 * @brief Submit Moonlight keyboard and mouse reports to the Vibeshine VHF driver.
 */
// standard includes
#include <algorithm>
#include <array>
#include <cmath>

// lib includes
#include <libvirtualgamepad/client.h>

// local includes
#include "vhf_keyboard.h"

namespace platf::virtualhid {
  namespace {
    /** @brief Own one VHF child until input refresh or shutdown. */
    struct input_device final: vhf_input {
      lvg::client client;  ///< Private driver connection.
      std::uint32_t generation = 0;  ///< Verified primary-display binding.
      bool opened = false;  ///< Only close a successfully acquired child.

      /** @brief Drain neutral reports before releasing the handle. */
      ~input_device() override {
        if (!opened) {
          return;
        }
        for (int attempt = 0; attempt < 50; ++attempt) {
          const auto result = client.close_keyboard_mouse();
          if (!result) {
            return;
          }
          if (result != ERROR_BUSY) {
            break;
          }
          Sleep(2);
        }
        (void) client.abort_keyboard_mouse();
      }

      /** @brief Retry only queue pressure, which rejects before mutation. */
      bool submit(std::uint16_t usage, bool pressed) override {
        auto request = lvg::km::request<lvg::km::keyboard_request>();
        request.usage = usage;
        request.pressed = pressed;
        return send(request);
      }

      bool relative(std::int16_t x, std::int16_t y, std::int8_t wheel, std::int8_t pan) override {
        auto request = lvg::km::request<lvg::km::relative_request>();
        request.x = x;
        request.y = y;
        request.wheel = wheel;
        request.pan = pan;
        return send(request);
      }

      bool button(std::uint8_t id, bool pressed) override {
        auto request = lvg::km::request<lvg::km::button_request>();
        request.button = id;
        request.pressed = pressed;
        return send(request);
      }

      std::pair<int, int> primary_size() const override {
        if (!generation) {
          return {};
        }
        return {GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
      }

      bool absolute(std::uint16_t x, std::uint16_t y) override {
        auto request = lvg::km::request<lvg::km::absolute_request>();
        request.x = x;
        request.y = y;
        request.target_generation = generation;
        return send(request);
      }

      /** @brief Only ERROR_BUSY guarantees that no input has been accepted. */
      bool send(const auto &request) {
        for (int attempt = 0; attempt < 5; ++attempt) {
          const auto result = client.submit_keyboard_mouse(request);
          if (result != ERROR_BUSY) {
            return result == ERROR_SUCCESS;
          }
          Sleep(1);
        }
        return false;
      }
    };
  }  // namespace

  std::shared_ptr<vhf_input> open_vhf_input() {
    auto device = std::make_shared<input_device>();
    lvg::km::query_response info {};
    if (device->client.connect() || device->client.query_keyboard_mouse(&info) || !(info.capabilities & lvg::km::keyboard) || device->client.open_keyboard_mouse()) {
      return {};
    }
    if (info.capabilities & lvg::km::primary_absolute_mouse) {
      device->generation = info.absolute_target_generation;
    }
    device->opened = true;
    return device;
  }

  bool vhf_input::move(int x, int y) {
    while (x || y) {
      const auto dx = static_cast<std::int16_t>(std::clamp(x, -32768, 32767));
      const auto dy = static_cast<std::int16_t>(std::clamp(y, -32768, 32767));
      if (!relative(dx, dy, 0, 0)) {
        return false;
      }
      x -= dx;
      y -= dy;
    }
    return true;
  }

  bool vhf_input::scroll(int distance, bool horizontal) {
    auto &remainder = horizontal ? horizontal_remainder : vertical_remainder;
    const auto total = static_cast<std::int64_t>(distance) + remainder;
    remainder = static_cast<int>(total % WHEEL_DELTA);
    auto ticks = total / WHEEL_DELTA;
    while (ticks) {
      const auto step = static_cast<std::int8_t>(std::clamp<std::int64_t>(ticks, -127, 127));
      if (!relative(0, 0, horizontal ? 0 : step, horizontal ? step : 0)) {
        return false;
      }
      ticks -= step;
    }
    return true;
  }

  std::optional<bool> vhf_input::position(float x, float y, int width, int height) {
    if (width < 2 || height < 2 || primary_size() != std::pair {width, height} || !std::isfinite(x) || !std::isfinite(y)) {
      return std::nullopt;
    }
    const auto scale = [](float value, int size) {
      return static_cast<std::uint16_t>(std::lround(std::clamp(static_cast<double>(value) / (size - 1), 0.0, 1.0) * 65535));
    };
    return absolute(scale(x, width), scale(y, height));
  }

  std::uint16_t keyboard_usage(std::uint16_t key, bool extended) {
    if (key >= 'A' && key <= 'Z') {
      return 4 + key - 'A';
    }
    if (key >= '1' && key <= '9') {
      return 0x1e + key - '1';
    }
    if (key >= VK_F1 && key <= VK_F12) {
      return 0x3a + key - VK_F1;
    }
    if (key >= VK_F13 && key <= VK_F24) {
      return 0x68 + key - VK_F13;
    }
    if (key >= VK_NUMPAD1 && key <= VK_NUMPAD9) {
      return 0x59 + key - VK_NUMPAD1;
    }
    switch (key) {
      case VK_RETURN:
        return extended ? 0x58 : 0x28;
      case VK_CONTROL:
        return extended ? 0xe4 : 0xe0;
      case VK_MENU:
        return extended ? 0xe6 : 0xe2;
      default:
        break;
    }
    static constexpr auto usages = [] {
      std::array<std::uint8_t, 256> table {};
      table['0'] = 0x27;
      table[VK_ESCAPE] = 0x29;
      table[VK_BACK] = 0x2a;
      table[VK_TAB] = 0x2b;
      table[VK_SPACE] = 0x2c;
      table[VK_OEM_MINUS] = 0x2d;
      table[VK_OEM_PLUS] = 0x2e;
      table[VK_OEM_4] = 0x2f;
      table[VK_OEM_6] = 0x30;
      table[VK_OEM_5] = 0x31;
      table[VK_OEM_1] = 0x33;
      table[VK_OEM_7] = 0x34;
      table[VK_OEM_3] = 0x35;
      table[VK_OEM_COMMA] = 0x36;
      table[VK_OEM_PERIOD] = 0x37;
      table[VK_OEM_2] = 0x38;
      table[VK_CAPITAL] = 0x39;
      table[VK_SNAPSHOT] = 0x46;
      table[VK_SCROLL] = 0x47;
      table[VK_PAUSE] = 0x48;
      table[VK_INSERT] = 0x49;
      table[VK_HOME] = 0x4a;
      table[VK_PRIOR] = 0x4b;
      table[VK_DELETE] = 0x4c;
      table[VK_END] = 0x4d;
      table[VK_NEXT] = 0x4e;
      table[VK_RIGHT] = 0x4f;
      table[VK_LEFT] = 0x50;
      table[VK_DOWN] = 0x51;
      table[VK_UP] = 0x52;
      table[VK_NUMLOCK] = 0x53;
      table[VK_DIVIDE] = 0x54;
      table[VK_MULTIPLY] = 0x55;
      table[VK_SUBTRACT] = 0x56;
      table[VK_ADD] = 0x57;
      table[VK_NUMPAD0] = 0x62;
      table[VK_DECIMAL] = 0x63;
      table[VK_OEM_102] = 0x64;
      table[VK_APPS] = 0x65;
      table[VK_LCONTROL] = 0xe0;
      table[VK_SHIFT] = table[VK_LSHIFT] = 0xe1;
      table[VK_LMENU] = 0xe2;
      table[VK_LWIN] = 0xe3;
      table[VK_RCONTROL] = 0xe4;
      table[VK_RSHIFT] = 0xe5;
      table[VK_RMENU] = 0xe6;
      table[VK_RWIN] = 0xe7;
      return table;
    }();
    return key < usages.size() ? usages[key] : 0;
  }
}  // namespace platf::virtualhid
