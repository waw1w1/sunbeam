/**
 * @file src/platform/windows/stream_assist.cpp
 * @brief Windows caret detection and virtual microphone playback for Moonbeam.
 */
#include "stream_assist.h"

// standard includes
#include <algorithm>
#include <cstring>
#include <string>

// lib includes
#include <boost/endian/conversion.hpp>

// platform includes
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <uiautomation.h>
#include <windows.h>
#include <wrl/client.h>

// local includes
#include "src/logging.h"

namespace stream::assist {
  using namespace std::chrono_literals;
  using Microsoft::WRL::ComPtr;

  std::uint32_t screen_t::position(int left, int bottom) const {
    const auto dx = std::int64_t {left} - x;
    const auto dy = std::int64_t {bottom} - y;
    if (dx < 0 || dx >= width || dy <= 0 || dy > height) {
      return 0;
    }
    return std::max<std::int64_t>(1, dy * 10000 / height);
  }

  bool decode(std::string_view packet, samples_t &samples) {
    static constexpr int steps[] = {
      7,
      8,
      9,
      10,
      11,
      12,
      13,
      14,
      16,
      17,
      19,
      21,
      23,
      25,
      28,
      31,
      34,
      37,
      41,
      45,
      50,
      55,
      60,
      66,
      73,
      80,
      88,
      97,
      107,
      118,
      130,
      143,
      157,
      173,
      190,
      209,
      230,
      253,
      279,
      307,
      337,
      371,
      408,
      449,
      494,
      544,
      598,
      658,
      724,
      796,
      876,
      963,
      1060,
      1166,
      1282,
      1411,
      1552,
      1707,
      1878,
      2066,
      2272,
      2499,
      2749,
      3024,
      3327,
      3660,
      4026,
      4428,
      4871,
      5358,
      5894,
      6484,
      7132,
      7845,
      8630,
      9493,
      10442,
      11487,
      12635,
      13899,
      15289,
      16818,
      18500,
      20350,
      22385,
      24623,
      27086,
      29794,
      32767
    };
    static constexpr int adjustment[] = {-1, -1, -1, -1, 2, 4, 6, 8};
    const auto p = reinterpret_cast<const unsigned char *>(packet.data());
    if (packet.size() != 168 || p[6] > 88 || p[7]) {
      return false;
    }
    int index = p[6];
    samples[0] = boost::endian::load_little_s16(p + 4);
    for (size_t i = 0; i < samples.size() - 1; ++i) {
      const int code = (p[8 + i / 2] >> ((i % 2) * 4)) & 15;
      const int step = steps[index];
      const int delta = (step >> 3) + (code & 1 ? step >> 2 : 0) + (code & 2 ? step >> 1 : 0) + (code & 4 ? step : 0);
      samples[i + 1] = std::clamp(samples[i] + (code & 8 ? -delta : delta), -32768, 32767);
      index = std::clamp(index + adjustment[code & 7], 0, 88);
    }
    return true;
  }

  bool cable(std::wstring_view adapter, std::wstring_view endpoint, bool capture) {
    return adapter == L"VB-Audio Virtual Cable" && endpoint == (capture ? L"CABLE Output" : L"CABLE Input");
  }

  bool chat_application(std::wstring_view name) {
    for (std::wstring_view app : {L"QQ.exe", L"Weixin.exe", L"WeChat.exe"}) {
      if (name.size() == app.size() && !_wcsnicmp(name.data(), app.data(), app.size())) {
        return true;
      }
    }
    return false;
  }

  bool chat_editor(std::wstring_view classes) {
    while (!classes.empty()) {
      const auto end = classes.find(L' ');
      const auto token = classes.substr(0, end);
      if (token == L"ProseMirror" || token == L"ExEditor-qq-msg-editor" || token == L"mmui::ChatInputField" || token == L"ChatInputField") {
        return true;
      }
      if (end == classes.npos) {
        break;
      }
      classes.remove_prefix(end + 1);
    }
    return false;
  }

  namespace {
    /** @brief Balance COM on the same worker that owns its interfaces. */
    struct apartment_t {
      HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

      ~apartment_t() {
        if (SUCCEEDED(hr)) {
          CoUninitialize();
        }
      }
    };

    /** @brief Read only a device-identification string from the endpoint property store. */
    std::wstring property(IPropertyStore *store, REFPROPERTYKEY key) {
      PROPVARIANT value {};
      std::wstring name;
      if (SUCCEEDED(store->GetValue(key, &value)) && value.vt == VT_LPWSTR && value.pwszVal) {
        name = value.pwszVal;
      }
      PropVariantClear(&value);
      return name;
    }

    /** @brief Require the standard endpoint in the requested direction. Never use a default output. */
    ComPtr<IMMDevice> cable_endpoint(IMMDeviceEnumerator *devices, EDataFlow flow) {
      ComPtr<IMMDeviceCollection> endpoints;
      UINT count = 0;
      if (FAILED(devices->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &endpoints)) || FAILED(endpoints->GetCount(&count))) {
        return {};
      }
      for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(endpoints->Item(i, &device)) && SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && cable(property(store.Get(), PKEY_DeviceInterface_FriendlyName), property(store.Get(), PKEY_Device_DeviceDesc), flow == eCapture)) {
          return device;
        }
      }
      return {};
    }

    /** @brief Check the application-facing microphone before sending audio to the other end of VB-CABLE. */
    bool open_cable(ComPtr<IMMDevice> &input, ComPtr<IAudioClient> &client, ComPtr<IAudioRenderClient> &writer, UINT32 &capacity) {
      ComPtr<IMMDeviceEnumerator> devices;
      if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&devices)))) {
        return false;
      }
      input = cable_endpoint(devices.Get(), eCapture);
      auto device = cable_endpoint(devices.Get(), eRender);
      WAVEFORMATEX format {WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
      return input && device && SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr, reinterpret_cast<void **>(client.GetAddressOf()))) &&
             SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 800000, 0, &format, nullptr)) &&
             SUCCEEDED(client->GetBufferSize(&capacity)) && capacity >= 320 &&
             SUCCEEDED(client->GetService(IID_PPV_ARGS(&writer))) && SUCCEEDED(client->Start());
    }

    /** @brief Ask a text provider for the active insertion point without reading text. */
    std::optional<POINT> caret(IUIAutomationElement *element, bool &read_only) {
      ComPtr<IUIAutomationTextPattern2> pattern;
      ComPtr<IUIAutomationTextRange> range;
      BOOL active = FALSE;
      if (FAILED(element->GetCurrentPatternAs(UIA_TextPattern2Id, IID_PPV_ARGS(&pattern))) || !pattern || FAILED(pattern->GetCaretRange(&active, &range)) || !active || !range) {
        return {};
      }
      VARIANT attribute {};
      if (SUCCEEDED(range->GetAttributeValue(UIA_IsReadOnlyAttributeId, &attribute))) {
        read_only = attribute.vt == VT_BOOL && attribute.boolVal;
      }
      VariantClear(&attribute);
      SAFEARRAY *rects = nullptr;
      std::optional<POINT> result;
      if (SUCCEEDED(range->GetBoundingRectangles(&rects)) && rects) {
        double *r = nullptr;
        if (SafeArrayGetDim(rects) == 1 && rects->rgsabound[0].cElements >= 4 && SafeArrayGetElemsize(rects) == sizeof(double) && SUCCEEDED(SafeArrayAccessData(rects, reinterpret_cast<void **>(&r)))) {
          if (r[3] > 0) {
            result = POINT {static_cast<LONG>(r[0]), static_cast<LONG>(r[1] + r[3])};
          }
          SafeArrayUnaccessData(rects);
        }
        SafeArrayDestroy(rects);
      }
      return result;
    }

    /** @brief Restrict custom hit testing to a foreground chat client. */
    bool chat_window(HWND window) {
      DWORD pid = 0;
      GetWindowThreadProcessId(window, &pid);
      HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
      if (!process) {
        return false;
      }
      wchar_t path[1024];
      DWORD length = std::size(path);
      const bool ok = QueryFullProcessImageNameW(process, 0, path, &length);
      CloseHandle(process);
      if (!ok) {
        return false;
      }
      const std::wstring_view file(path, length);
      return chat_application(file.substr(file.find_last_of(L'\\') + 1));
    }

    /** @brief Check a hit and its parents. Do not inspect names, values or chat content. */
    std::uint32_t chat_position(IUIAutomation *automation, screen_t screen, HWND foreground, POINT native, bool has_native) {
      CURSORINFO cursor {sizeof(cursor)};
      if (!GetCursorInfo(&cursor)) {
        return 0;
      }
      const auto hit = cursor.ptScreenPos;
      if (GetAncestor(WindowFromPoint(hit), GA_ROOT) != foreground) {
        return 0;
      }
      const bool ibeam = cursor.hCursor == LoadCursorW(nullptr, MAKEINTRESOURCEW(32513));
      const bool near_caret = has_native && std::abs(native.y - hit.y) <= 48;
      ComPtr<IUIAutomationElement> element;
      ComPtr<IUIAutomationTreeWalker> walker;
      if (automation) {
        automation->ElementFromPoint(hit, &element);
        automation->get_RawViewWalker(&walker);
      }
      bool text = false;
      for (int depth = 0; element && depth < 7; ++depth) {
        CONTROLTYPEID type = 0;
        BOOL enabled = FALSE;
        if (FAILED(element->get_CurrentControlType(&type)) || FAILED(element->get_CurrentIsEnabled(&enabled)) || !enabled) {
          return 0;
        }
        if (type == UIA_ButtonControlTypeId || type == UIA_HyperlinkControlTypeId || type == UIA_ListItemControlTypeId || type == UIA_ListControlTypeId || type == UIA_MenuItemControlTypeId || type == UIA_ToolBarControlTypeId) {
          return 0;
        }
        text |= type == UIA_TextControlTypeId;
        if (type == UIA_WindowControlTypeId || type == UIA_DocumentControlTypeId) {
          break;
        }
        BSTR classes = nullptr;
        element->get_CurrentClassName(&classes);
        const bool editor = classes && chat_editor(classes);
        SysFreeString(classes);
        ComPtr<IUIAutomationValuePattern> value;
        BOOL locked = FALSE;
        const bool has_value = SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&value))) && value && SUCCEEDED(value->get_CurrentIsReadOnly(&locked));
        if (has_value && locked) {
          return 0;
        }
        BOOL focused = FALSE;
        element->get_CurrentHasKeyboardFocus(&focused);
        if (editor || type == UIA_EditControlTypeId || (has_value && focused && ibeam)) {
          bool read_only = false;
          const auto point = caret(element.Get(), read_only);
          if (read_only) {
            return 0;
          }
          if (point) {
            return screen.position(point->x, point->y);
          }
          if (near_caret) {
            return screen.position(native.x, native.y);
          }
          return screen.position(hit.x, hit.y + 16);
        }
        ComPtr<IUIAutomationElement> parent;
        if (!walker || FAILED(walker->GetParentElement(element.Get(), &parent))) {
          break;
        }
        element = std::move(parent);
      }
      // Some Qt builds expose only a window. Never infer a field from window geometry.
      if (text || (!ibeam && !near_caret)) {
        return 0;
      }
      return near_caret ? screen.position(native.x, native.y) : screen.position(hit.x, hit.y + 16);
    }

    /** @brief Prefer the Windows caret and use the focused editable element for browser controls. */
    std::uint32_t detect(IUIAutomation *automation, screen_t screen) {
      screen.x += GetSystemMetrics(SM_XVIRTUALSCREEN);
      screen.y += GetSystemMetrics(SM_YVIRTUALSCREEN);
      GUITHREADINFO info {sizeof(info)};
      POINT native {};
      bool has_native = GetGUIThreadInfo(0, &info) && info.hwndCaret && info.rcCaret.bottom > info.rcCaret.top;
      if (has_native) {
        native = {info.rcCaret.left, info.rcCaret.bottom};
        has_native = ClientToScreen(info.hwndCaret, &native);
      }
      const auto foreground = GetForegroundWindow();
      if (foreground && chat_window(foreground)) {
        return chat_position(automation, screen, foreground, native, has_native);
      }
      if (has_native) {
        wchar_t name[64] {};
        GetClassNameW(info.hwndCaret, name, std::size(name));
        if (!_wcsicmp(name, L"Edit") || !_wcsnicmp(name, L"RichEdit", 8)) {
          return (GetWindowLongPtrW(info.hwndCaret, GWL_STYLE) & ES_READONLY) ? 0 : screen.position(native.x, native.y);
        }
      }
      ComPtr<IUIAutomationElement> element;
      CONTROLTYPEID type = 0;
      if (!automation || FAILED(automation->GetFocusedElement(&element)) || !element || FAILED(element->get_CurrentControlType(&type)) || (type != UIA_EditControlTypeId && type != UIA_DocumentControlTypeId)) {
        return 0;
      }
      ComPtr<IUIAutomationValuePattern> value;
      BOOL locked = FALSE;
      if (SUCCEEDED(element->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(&value))) && value && SUCCEEDED(value->get_CurrentIsReadOnly(&locked)) && locked) {
        return 0;
      }
      bool read_only = false;
      auto point = caret(element.Get(), read_only);
      if (read_only) {
        return 0;
      }
      if (point) {
        return screen.position(point->x, point->y);
      }
      if (has_native) {
        return screen.position(native.x, native.y);
      }
      RECT bounds {};
      if (type != UIA_EditControlTypeId || FAILED(element->get_CurrentBoundingRectangle(&bounds))) {
        return 0;
      }
      // Multiline controls without a text provider expose only the whole editor.
      POINT cursor;
      if (bounds.bottom - bounds.top > 100 && GetCursorPos(&cursor) && PtInRect(&bounds, cursor)) {
        return screen.position(cursor.x, std::min(cursor.y + 16, bounds.bottom));
      }
      return screen.position((bounds.left + bounds.right) / 2, bounds.bottom);
    }
  }  // namespace

  std::wstring cable_capture_id(IMMDeviceEnumerator *devices) {
    const auto input = cable_endpoint(devices, eCapture);
    LPWSTR id = nullptr;
    if (!input || !cable_endpoint(devices, eRender) || FAILED(input->GetId(&id)) || !id) {
      return {};
    }
    std::wstring result(id);
    CoTaskMemFree(id);
    return result;
  }

  session_t::~session_t() {
    {
      std::lock_guard lock(mutex);
      focus_worker.request_stop();
      audio_worker.request_stop();
    }
    changed.notify_all();
  }

  void session_t::display(screen_t bounds) {
    std::lock_guard lock(mutex);
    screen = bounds;
    tap = 0;
    result.reset();
    changed.notify_all();
  }

  void session_t::configure(std::string_view packet, bool keyboard) {
    const auto p = reinterpret_cast<const unsigned char *>(packet.data());
    if (packet.size() != 12 || boost::endian::load_big_u32(p) != 1) {
      return;
    }
    const auto flags = boost::endian::load_big_u32(p + 4);
    if (flags & ~3u) {
      return;
    }
    const auto id = boost::endian::load_big_u32(p + 8);
    std::lock_guard lock(mutex);
    if (enabled != bool(flags & 2)) {
      enabled = flags & 2;
      ++generation;
      frames = {};
      mic = 0;
      if (enabled && !audio_worker.joinable()) {
        audio_worker = std::jthread([this](std::stop_token stop) {
          render(stop);
        });
      }
    }
    // A settings-only microphone change must not cancel an in-flight click.
    if (!id) {
      if (!keyboard || !(flags & 1)) {
        tap = 0;
        result.reset();
      }
      report = true;
      changed.notify_all();
      return;
    }
    tap = keyboard && (flags & 1) ? id : 0;
    result.reset();
    if (tap) {
      deadline = std::chrono::steady_clock::now() + 85ms;
      if (!focus_worker.joinable()) {
        focus_worker = std::jthread([this](std::stop_token stop) {
          focus(stop);
        });
      }
    } else {
      result.emplace(id, 0);
    }
    changed.notify_all();
  }

  bool microphone_queue_t::push(std::string_view packet) {
    samples_t samples;
    if (!decode(packet, samples)) {
      return false;
    }
    const auto seq = boost::endian::load_big_u32(reinterpret_cast<const unsigned char *>(packet.data()));
    if (last_sequence && static_cast<std::int32_t>(seq - *last_sequence) <= 0) {
      return false;
    }
    last_sequence = seq;
    if (frames.size() == 3) {
      frames.pop_front();
    }
    frames.push_back(samples);
    return true;
  }

  samples_t microphone_queue_t::pop() {
    auto samples = frames.front();
    frames.pop_front();
    return samples;
  }

  void session_t::receive(std::string_view packet) {
    std::lock_guard lock(mutex);
    if (mic == 1 && frames.push(packet)) {
      changed.notify_all();
    }
  }

  bool session_t::pending() {
    std::lock_guard lock(mutex);
    return tap || report || result || (enabled && !mic);
  }

  std::optional<std::array<std::uint8_t, 16>> session_t::poll() {
    std::lock_guard lock(mutex);
    if (!result && (!report || (enabled && !mic))) {
      return {};
    }
    std::array<std::uint8_t, 16> reply {};
    boost::endian::store_big_u32(reply.data(), 1);
    if (result) {
      boost::endian::store_big_u32(reply.data() + 4, result->first);
      boost::endian::store_big_u32(reply.data() + 8, result->second);
      result.reset();
    }
    boost::endian::store_big_u32(reply.data() + 12, mic);
    report = false;
    return reply;
  }

  void session_t::focus(std::stop_token stop) {
    apartment_t apartment;
    ComPtr<IUIAutomation> automation;
    if (SUCCEEDED(apartment.hr)) {
      CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation));
    }
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
      changed.wait(lock, [&] {
        return stop.stop_requested() || tap;
      });
      const auto id = tap;
      const auto due = deadline;
      if (changed.wait_until(lock, due, [&] {
            return stop.stop_requested() || tap != id || deadline != due;
          })) {
        continue;
      }
      const auto bounds = screen;
      lock.unlock();
      auto y = bounds.width > 0 && bounds.height > 0 ? detect(automation.Get(), bounds) : 0;
      // Chromium and Qt can publish the new accessibility tree after mouse-up.
      for (auto delay : {100ms, 250ms}) {
        if (y || bounds.width <= 0 || bounds.height <= 0 || std::chrono::steady_clock::now() >= due + 600ms) {
          break;
        }
        lock.lock();
        const bool cancelled = changed.wait_until(lock, due + delay, [&] {
          return stop.stop_requested() || tap != id || deadline != due;
        });
        lock.unlock();
        if (cancelled) {
          break;
        }
        y = detect(automation.Get(), bounds);
      }
      lock.lock();
      if (tap == id && deadline == due) {
        result.emplace(id, y);
        tap = 0;
      }
    }
  }

  void session_t::render(std::stop_token stop) {
    apartment_t apartment;
    std::uint64_t handled = 0;
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
      changed.wait(lock, [&] {
        return stop.stop_requested() || (enabled && generation != handled);
      });
      if (stop.stop_requested()) {
        break;
      }
      handled = generation;
      const auto cancelled = [&] {
        return stop.stop_requested() || generation != handled;
      };
      lock.unlock();
      ComPtr<IAudioClient> client;
      ComPtr<IAudioRenderClient> writer;
      UINT32 capacity = 0;
      // A shared cable must not mix speech from different clients.
      static std::mutex cable_owner;
      std::unique_lock ownership(cable_owner, std::try_to_lock);
      ComPtr<IMMDevice> input;
      bool ready = ownership && SUCCEEDED(apartment.hr) && open_cable(input, client, writer, capacity);
      if (!ready) {
        BOOST_LOG(warning) << "Phone microphone unavailable. Enable CABLE Input and CABLE Output, close other phone microphone sessions, or restart Windows after installing VB-CABLE.";
      }
      lock.lock();
      if (ready && !cancelled()) {
        mic = 1;
        report = true;
      }
      auto check_endpoint = std::chrono::steady_clock::now() + 250ms;
      while (ready && !cancelled()) {
        changed.wait_for(lock, 250ms, [&] {
          return cancelled() || !frames.empty();
        });
        if (cancelled()) {
          break;
        }
        lock.unlock();
        if (std::chrono::steady_clock::now() >= check_endpoint) {
          DWORD state = 0;
          ready = SUCCEEDED(input->GetState(&state)) && state == DEVICE_STATE_ACTIVE;
          check_endpoint = std::chrono::steady_clock::now() + 250ms;
        }
        UINT32 used = 0;
        ready = ready && SUCCEEDED(client->GetCurrentPadding(&used));
        lock.lock();
        if (!ready || cancelled() || frames.empty()) {
          continue;
        }
        if (used + 320 > capacity || used > 480) {
          changed.wait_for(lock, 4ms, cancelled);
          continue;
        }
        auto samples = frames.pop();
        lock.unlock();
        BYTE *data = nullptr;
        ready = SUCCEEDED(writer->GetBuffer(320, &data));
        if (ready) {
          std::memcpy(data, samples.data(), sizeof(samples));
          ready = SUCCEEDED(writer->ReleaseBuffer(320, 0));
        }
        lock.lock();
      }
      if (!cancelled()) {
        mic = 2;
        report = true;
        frames = {};
      }
      lock.unlock();
      input.Reset();
      if (client) {
        client->Stop();
      }
      writer.Reset();
      client.Reset();
      lock.lock();
    }
  }
}  // namespace stream::assist
