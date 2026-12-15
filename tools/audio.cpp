/**
 * @file tools/audio.cpp
 * @brief Handles collecting audio device information from Windows.
 */
#define INITGUID

// platform includes
#include <array>
#include <Audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <iostream>
#include <locale>
#include <mmdeviceapi.h>
#include <roapi.h>

// local includes
#include "src/platform/windows/com_ptr.h"
#include "src/platform/windows/utf_utils.h"
#include "src/utility.h"

using namespace std::literals;

int device_state_filter = DEVICE_STATE_ACTIVE;

namespace audio {
  using device_enum_t = platf::com_ptr_t<IMMDeviceEnumerator>;  ///< Endpoint enumerator.
  using collection_t = platf::com_ptr_t<IMMDeviceCollection>;  ///< Matching endpoints.
  using prop_t = platf::com_ptr_t<IPropertyStore>;  ///< Device property store.
  using device_t = platf::com_ptr_t<IMMDevice>;  ///< Endpoint being probed.
  using audio_client_t = platf::com_ptr_t<IAudioClient>;  ///< WASAPI client for a mix format probe.
  using wave_format_t = platf::task_ptr_t<WAVEFORMATEX>;  ///< Mix format descriptor.
  using wstring_t = platf::task_ptr_t<WCHAR>;  ///< Endpoint ID.

  /**
   * @brief Speaker layout available for audio device probing.
   */
  struct format_t {
    std::string_view name;  ///< Display name of the speaker layout.
    int channels;  ///< Number of channels in the layout.
    int channel_mask;  ///< Windows speaker-position mask.
  };

  /**
   * @brief Speaker layouts tested when probing an audio device.
   */
  constexpr std::array<format_t, 6> formats {{
    {"Mono"sv, 1, KSAUDIO_SPEAKER_MONO},
    {"Stereo"sv, 2, KSAUDIO_SPEAKER_STEREO},
    {"Quadraphonic"sv, 4, KSAUDIO_SPEAKER_QUAD},
    {"Surround 5.1 (Side)"sv, 6, KSAUDIO_SPEAKER_5POINT1_SURROUND},
    {"Surround 5.1 (Back)"sv, 6, KSAUDIO_SPEAKER_5POINT1},
    {"Surround 7.1"sv, 8, KSAUDIO_SPEAKER_7POINT1_SURROUND},
  }};

  /**
   * @brief Adjust the endpoint mix format for a speaker layout probe.
   * @param wave_format Endpoint mix format.
   * @param format Channel count and speaker positions to try.
   */
  void set_wave_format(audio::wave_format_t &wave_format, const format_t &format) {
    wave_format->nChannels = format.channels;
    wave_format->nBlockAlign = wave_format->nChannels * wave_format->wBitsPerSample / 8;
    wave_format->nAvgBytesPerSec = wave_format->nSamplesPerSec * wave_format->nBlockAlign;

    if (wave_format->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
      // Access the extended format through proper offsetting
      // WAVEFORMATEXTENSIBLE has WAVEFORMATEX as first member, so this is safe
      const auto ext_format =
        static_cast<PWAVEFORMATEXTENSIBLE>(static_cast<void *>(wave_format.get()));
      ext_format->dwChannelMask = format.channel_mask;
    }
  }

  audio_client_t make_audio_client(device_t &device, const format_t &format) {
    audio_client_t audio_client;
    auto status = device->Activate(
      IID_IAudioClient,
      CLSCTX_ALL,
      nullptr,
      static_cast<void **>(static_cast<void *>(&audio_client))
    );

    if (FAILED(status)) {
      std::cout << "Couldn't activate Device: [0x"sv << util::hex(status).to_string_view() << ']' << std::endl;

      return nullptr;
    }

    wave_format_t wave_format;
    status = audio_client->GetMixFormat(&wave_format);

    if (FAILED(status)) {
      std::cout << "Couldn't acquire Wave Format [0x"sv << util::hex(status).to_string_view() << ']' << std::endl;

      return nullptr;
    }

    set_wave_format(wave_format, format);

    status = audio_client->Initialize(
      AUDCLNT_SHAREMODE_SHARED,
      AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
      0,
      0,
      wave_format.get(),
      nullptr
    );

    if (status) {
      return nullptr;
    }

    return audio_client;
  }

  void print_device(device_t &device) {
    audio::wstring_t wstring;
    DWORD device_state;

    device->GetState(&device_state);
    device->GetId(&wstring);

    audio::prop_t prop;
    device->OpenPropertyStore(STGM_READ, &prop);

    platf::prop_var_t adapter_friendly_name;
    platf::prop_var_t device_friendly_name;
    platf::prop_var_t device_desc;

    prop->GetValue(PKEY_Device_FriendlyName, &device_friendly_name.prop);
    prop->GetValue(PKEY_DeviceInterface_FriendlyName, &adapter_friendly_name.prop);
    prop->GetValue(PKEY_Device_DeviceDesc, &device_desc.prop);

    if (!(device_state & device_state_filter)) {
      return;
    }

    std::wstring device_state_string;
    switch (device_state) {
      case DEVICE_STATE_ACTIVE:
        device_state_string = L"Active"s;
        break;
      case DEVICE_STATE_DISABLED:
        device_state_string = L"Disabled"s;
        break;
      case DEVICE_STATE_UNPLUGGED:
        device_state_string = L"Unplugged"s;
        break;
      case DEVICE_STATE_NOTPRESENT:
        device_state_string = L"Not present"s;
        break;
      default:
        device_state_string = L"Unknown"s;
        break;
    }

    std::string current_format = "Unknown";
    for (const auto &format : formats) {
      // This will fail for any format that's not the mix format for this device,
      // so we can take the first match as the current format to display.
      if (auto audio_client = make_audio_client(device, format)) {
        current_format = std::string(format.name);
        break;
      }
    }

    auto safe_wstring_output = [](const wchar_t *wstr) -> std::string {
      if (!wstr) {
        return "Unknown";
      }
      return utf_utils::to_utf8(std::wstring(wstr));
    };

    std::cout << "===== Device =====" << std::endl;
    std::cout << "Device ID           : " << utf_utils::to_utf8(std::wstring(wstring.get())) << std::endl;
    std::cout << "Device name         : " << safe_wstring_output(device_friendly_name.prop.pwszVal) << std::endl;
    std::cout << "Adapter name        : " << safe_wstring_output(adapter_friendly_name.prop.pwszVal) << std::endl;
    std::cout << "Device description  : " << safe_wstring_output(device_desc.prop.pwszVal) << std::endl;
    std::cout << "Device state        : " << utf_utils::to_utf8(device_state_string) << std::endl;
    std::cout << "Current format      : " << current_format << std::endl;
    std::cout << std::endl;
  }
}  // namespace audio

void print_help() {
  std::cout
    << "==== Help ===="sv << std::endl
    << "Usage:"sv << std::endl
    << "    audio-info [Active|Disabled|Unplugged|Not-Present]" << std::endl;
}

int main(int argc, char *argv[]) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_SPEED_OVER_MEMORY);

  auto fg = util::fail_guard([]() {
    CoUninitialize();
  });

  if (argc > 1) {
    device_state_filter = 0;
  }

  for (auto x = 1; x < argc; ++x) {
    for (auto p = argv[x]; *p != '\0'; ++p) {
      if (*p == ' ') {
        *p = '-';

        continue;
      }

      *p = std::tolower(*p);
    }

    if (argv[x] == "active"sv) {
      device_state_filter |= DEVICE_STATE_ACTIVE;
    } else if (argv[x] == "disabled"sv) {
      device_state_filter |= DEVICE_STATE_DISABLED;
    } else if (argv[x] == "unplugged"sv) {
      device_state_filter |= DEVICE_STATE_UNPLUGGED;
    } else if (argv[x] == "not-present"sv) {
      device_state_filter |= DEVICE_STATE_NOTPRESENT;
    } else {
      print_help();
      return 2;
    }
  }

  audio::device_enum_t device_enum;
  HRESULT status = CoCreateInstance(
    CLSID_MMDeviceEnumerator,
    nullptr,
    CLSCTX_ALL,
    IID_IMMDeviceEnumerator,
    static_cast<void **>(static_cast<void *>(&device_enum))
  );

  if (FAILED(status)) {
    std::cout << "Couldn't create Device Enumerator: [0x"sv << util::hex(status).to_string_view() << ']' << std::endl;

    return -1;
  }

  audio::collection_t collection;
  status = device_enum->EnumAudioEndpoints(eRender, device_state_filter, &collection);

  if (FAILED(status)) {
    std::cout << "Couldn't enumerate: [0x"sv << util::hex(status).to_string_view() << ']' << std::endl;

    return -1;
  }

  UINT count;
  collection->GetCount(&count);

  std::cout << "====== Found "sv << count << " audio devices ======"sv << std::endl;
  for (auto x = 0; x < count; ++x) {
    audio::device_t device;
    collection->Item(x, &device);

    audio::print_device(device);
  }

  return 0;
}
