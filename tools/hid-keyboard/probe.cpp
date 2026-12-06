/**
 * @file tools/hid-keyboard/probe.cpp
 * @brief Verify one F24 press and release through a newly enumerated VHF keyboard.
 */
// standard includes
#include <cstdio>
#include <set>
#include <string_view>
#include <vector>

// lib includes
#include <libvirtualgamepad/client.h>

// local includes
#include "../../src/platform/windows/vhf_keyboard.h"

namespace {
  /** @brief Track ordered F24 edges from the selected keyboard only. */
  struct observer {
    HANDLE device {};  ///< Newly enumerated keyboard.
    int edges {};  ///< Number of matched edges.

    /** @brief Ignore unrelated devices, keys, repeats and out-of-order edges. */
    void receive(HANDLE source, UINT key, bool released) {
      if (device && source == device && key == VK_F24 && edges < 2 && released == (edges == 1)) {
        ++edges;
      }
    }
  };

  /** @brief Enumerate Raw Input keyboards, failing closed on topology changes. */
  bool keyboards(std::set<HANDLE> &result) {
    UINT count = 0;
    if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) != 0) {
      return false;
    }
    std::vector<RAWINPUTDEVICELIST> list(count);
    const auto size = GetRawInputDeviceList(list.data(), &count, sizeof(RAWINPUTDEVICELIST));
    if (size == UINT(-1) || size > list.size()) {
      return false;
    }
    for (UINT i = 0; i < size; ++i) {
      if (list[i].dwType == RIM_TYPEKEYBOARD) {
        result.insert(list[i].hDevice);
      }
    }
    return true;
  }

  /** @brief Read keyboard messages on a private message-only window. */
  LRESULT CALLBACK receive(HWND window, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_INPUT) {
      RAWINPUT data {};
      UINT size = sizeof(data);
      auto state = reinterpret_cast<observer *>(GetWindowLongPtrW(window, GWLP_USERDATA));
      if (state && GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, &data, &size, sizeof(RAWINPUTHEADER)) != UINT(-1) && data.header.dwType == RIM_TYPEKEYBOARD) {
        state->receive(data.header.hDevice, data.data.keyboard.VKey, data.data.keyboard.Flags & RI_KEY_BREAK);
      }
    }
    return DefWindowProcW(window, msg, w, l);
  }

  /** @brief Send a single key pair after detecting exactly one new keyboard. */
  bool verify(auto submit, const std::set<HANDLE> &before, observer &state) {
    for (int n = 0; n < 100 && !state.device; ++n) {
      Sleep(50);
      std::set<HANDLE> now;
      if (!keyboards(now)) {
        continue;
      }
      for (auto device : now) {
        if (!before.contains(device)) {
          if (state.device) {
            return false;
          }
          state.device = device;
        }
      }
    }
    if (!state.device) {
      std::puts("No new Raw Input keyboard");
      return false;
    }
    if (!submit(true) || !submit(false)) {
      return false;
    }
    const auto end = GetTickCount64() + 3000;
    while (state.edges < 2 && GetTickCount64() < end) {
      MSG msg {};
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        DispatchMessageW(&msg);
      }
      Sleep(5);
    }
    std::printf("New keyboard %p: %d/2 F24 edges\n", state.device, state.edges);
    return state.edges == 2;
  }
}  // namespace

/** @brief Query by default. Only an explicit verification mode creates a device and submits input. */
int main(int argc, char **argv) {
  const std::string_view mode = argc == 2 ? argv[1] : "";
  observer state;
  if (argc == 2 && mode == "--self-test") {
    state.device = &state;
    state.receive(nullptr, VK_F24, false);
    state.receive(&state, VK_F23, false);
    state.receive(&state, VK_F24, true);
    if (state.edges != 0) {
      return 1;
    }
    state.receive(&state, VK_F24, false);
    state.receive(&state, VK_F24, false);
    state.receive(nullptr, VK_F24, true);
    if (state.edges != 1) {
      return 1;
    }
    state.receive(&state, VK_F24, true);
    return state.edges == 2 ? 0 : 1;
  }
  if (argc != 1 && (argc != 2 || (mode != "--verify" && mode != "--verify-sunshine"))) {
    std::puts("Usage: hid_keyboard_probe [--verify|--verify-sunshine|--self-test]");
    return 2;
  }
  lvg::client client;
  auto status = client.connect();
  if (status) {
    std::printf("connect: %lu\n", status);
    return 3;
  }
  lvg::km::query_response info {};
  status = client.query_keyboard_mouse(&info);
  std::printf("query: %lu, capabilities: 0x%lx\n", status, static_cast<unsigned long>(info.capabilities));
  if (status || !(info.capabilities & lvg::km::keyboard)) {
    return 4;
  }
  if (mode.empty()) {
    return 0;
  }
  WNDCLASSW wc {};
  wc.lpfnWndProc = receive;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"SunshineKeyboardProbe";
  if (!RegisterClassW(&wc)) {
    return 5;
  }
  HWND window = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
  if (!window) {
    return 5;
  }
  SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
  RAWINPUTDEVICE keyboard {1, 6, RIDEV_INPUTSINK, window};
  std::set<HANDLE> before;
  if (!RegisterRawInputDevices(&keyboard, 1, sizeof(keyboard)) || !keyboards(before)) {
    return 5;
  }
  if (mode == "--verify-sunshine") {
    client.close();
    auto device = platf::virtualhid::open_vhf_input();
    if (!device) {
      return 6;
    }
    const bool observed = verify([&](bool down) {
      return device->submit(platf::virtualhid::keyboard_usage(VK_F24, false), down);
    },
                                 before,
                                 state);
    device.reset();
    DestroyWindow(window);
    for (int n = 0; observed && n < 100; ++n) {
      std::set<HANDLE> remaining;
      if (keyboards(remaining) && !remaining.contains(state.device)) {
        return 0;
      }
      Sleep(20);
    }
    return 7;
  }
  status = client.open_keyboard_mouse();
  if (status) {
    std::printf("open: %lu\n", status);
    return 6;
  }
  const bool ok = verify([&](bool down) {
    auto request = lvg::km::request<lvg::km::keyboard_request>();
    request.usage = 0x73;  // USB HID Keyboard F24.
    request.pressed = down;
    return client.submit_keyboard_mouse(request) == ERROR_SUCCESS;
  },
                         before,
                         state);
  for (int n = 0; n < 100; ++n) {
    status = client.close_keyboard_mouse();
    if (status != ERROR_BUSY) {
      break;
    }
    Sleep(10);
  }
  if (status) {
    std::printf("close: %lu, abort: %lu\n", status, client.abort_keyboard_mouse());
  }
  DestroyWindow(window);
  return ok && !status ? 0 : 7;
}
