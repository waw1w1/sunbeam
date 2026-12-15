/**
 * @file tests/unit/platform/windows/test_audio.cpp
 * @brief Tests for Windows audio sink selection and endpoint-change handling.
 */

// test includes
#include "../../../tests_common.h"

#ifdef _WIN32
  // standard includes
  #include <array>
  #include <chrono>
  #include <cstdlib>
  #include <cstring>
  #include <functional>
  #include <string>
  #include <tuple>
  #include <type_traits>
  #include <vector>

  // platform includes
  #include <audioclient.h>
  #include <endpointvolume.h>
  #include <functiondiscoverykeys_devpkey.h>
  #include <mmdeviceapi.h>
  #include <mmreg.h>
  #include <propsys.h>

  // local includes
  #include "src/config.h"
  #include "src/platform/common.h"
  #include "src/platform/windows/audio_restore.h"
  #include "src/platform/windows/com_ptr.h"
  #include "src/platform/windows/stream_assist.h"

namespace platf::audio::tests {
  std::vector<WAVEFORMATEXTENSIBLE> virtual_sink_waveformats(WORD channel_count);
  /** @brief Get the production label for a virtual speaker format. */
  std::string describe_waveformat(const WAVEFORMATEXTENSIBLE &format);
  int initialize_audio_control(const std::function<std::remove_pointer_t<decltype(&CoCreateInstance)>> &create_instance);
  std::optional<sink_t> configured_sink_info();
  bool finish_test_capture(IMMDeviceEnumerator *enumerator, bool mute);
  int set_external_sink(const std::string &sink);
  bool sink_device_available(const std::string &sink, IMMDeviceEnumerator *device_enum);
  bool microphone_available(const std::string &assigned_sink, const std::string &configured_sink, IMMDeviceEnumerator *device_enum);
  bool capture_follows_default_device(IMMDeviceEnumerator *device_enum, IMMDevice *capture_device);
  std::vector<bool> check_default_endpoint_changes(IMMDeviceEnumerator *device_enum, const std::vector<std::chrono::milliseconds> &times);
  capture_e sample_with_endpoint_notifications(IMMDeviceEnumerator *device_enum, IMMDevice *capture_device, IAudioCaptureClient *audio_capture, const std::function<void(IMMNotificationClient &)> &notify = {});
}  // namespace platf::audio::tests

namespace {
  class fake_property_store_t final: public IPropertyStore {
  public:
    explicit fake_property_store_t(std::wstring friendly_name):
        friendly_name {std::move(friendly_name)} {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **object) override {  // NOSONAR(cpp:S5008): required by the Windows COM interface
      *object = nullptr;
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
      return 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
      return 1;
    }

    HRESULT STDMETHODCALLTYPE GetCount(DWORD *property_count) override {
      *property_count = friendly_name.empty() ? 0 : 1;
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetAt(DWORD, PROPERTYKEY *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetValue(REFPROPERTYKEY key, PROPVARIANT *value) override {
      const auto &name = !adapter.empty() && IsEqualPropertyKey(key, PKEY_DeviceInterface_FriendlyName) ? adapter : friendly_name;
      if (name.empty()) {
        return E_NOTIMPL;
      }

      const auto byte_count = (name.size() + 1) * sizeof(wchar_t);
      value->pwszVal = static_cast<wchar_t *>(CoTaskMemAlloc(byte_count));
      if (!value->pwszVal) {
        return E_OUTOFMEMORY;
      }

      std::memcpy(value->pwszVal, name.c_str(), byte_count);
      value->vt = VT_LPWSTR;
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetValue(REFPROPERTYKEY, REFPROPVARIANT) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Commit() override {
      return E_NOTIMPL;
    }

    std::wstring friendly_name;
    std::wstring adapter;  ///< Optional adapter name distinct from the endpoint description.
  };

  /** @brief Endpoint volume recording actual WASAPI mute calls. */
  class fake_volume_t final: public IAudioEndpointVolume {
  public:
    BOOL muted = FALSE;
    unsigned writes = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override {
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
      return 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
      return 1;
    }

    HRESULT STDMETHODCALLTYPE RegisterControlChangeNotify(IAudioEndpointVolumeCallback *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE UnregisterControlChangeNotify(IAudioEndpointVolumeCallback *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetChannelCount(UINT *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetMasterVolumeLevel(FLOAT, LPCGUID) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetMasterVolumeLevelScalar(FLOAT, LPCGUID) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMasterVolumeLevel(FLOAT *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetMasterVolumeLevelScalar(FLOAT *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetChannelVolumeLevel(UINT, FLOAT, LPCGUID) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetChannelVolumeLevelScalar(UINT, FLOAT, LPCGUID) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetChannelVolumeLevel(UINT, FLOAT *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetChannelVolumeLevelScalar(UINT, FLOAT *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetMute(BOOL value, LPCGUID) override {
      muted = value;
      ++writes;
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetMute(WINBOOL *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVolumeStepInfo(UINT *, UINT *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE VolumeStepUp(LPCGUID) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE VolumeStepDown(LPCGUID) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE QueryHardwareSupport(DWORD *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetVolumeRange(FLOAT *, FLOAT *, FLOAT *) override {
      return E_NOTIMPL;
    }
  };

  class fake_device_t final: public IMMDevice {
  public:
    fake_device_t(std::wstring id, std::wstring friendly_name):
        id {std::move(id)},
        properties {std::move(friendly_name)} {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **object) override {  // NOSONAR(cpp:S5008): required by the Windows COM interface
      *object = nullptr;
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
      return 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
      return 1;
    }

    fake_volume_t volume;

    HRESULT STDMETHODCALLTYPE Activate(REFIID iid, DWORD, PROPVARIANT *, void **object) override {
      if (iid == __uuidof(IAudioEndpointVolume)) {
        *object = &volume;
        volume.AddRef();
        return S_OK;
      }  // NOSONAR(cpp:S5008): required by the Windows COM interface
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE OpenPropertyStore(DWORD, IPropertyStore **property_store) override {
      properties.AddRef();
      *property_store = &properties;
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetId(LPWSTR *device_id) override {
      ++get_id_calls;
      if (get_id_failures > 0) {
        --get_id_failures;
        return E_FAIL;
      }

      const auto byte_count = (id.size() + 1) * sizeof(wchar_t);
      *device_id = static_cast<wchar_t *>(CoTaskMemAlloc(byte_count));
      if (!*device_id) {
        return E_OUTOFMEMORY;
      }

      std::memcpy(*device_id, id.c_str(), byte_count);
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetState(DWORD *device_state) override {
      ++get_state_calls;
      if (FAILED(state_status)) {
        return state_status;
      }

      *device_state = state;
      return S_OK;
    }

    std::wstring id;
    fake_property_store_t properties;
    HRESULT state_status = S_OK;
    DWORD state = DEVICE_STATE_ACTIVE;
    int get_state_calls = 0;
    int get_id_calls = 0;
    int get_id_failures = 0;
  };

  class fake_device_collection_t final: public IMMDeviceCollection {
  public:
    explicit fake_device_collection_t(fake_device_t &device):
        device {device} {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **object) override {  // NOSONAR(cpp:S5008): required by the Windows COM interface
      *object = nullptr;
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
      return 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
      return 1;
    }

    HRESULT STDMETHODCALLTYPE GetCount(UINT *device_count) override {
      *device_count = 1;
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Item(UINT index, IMMDevice **item) override {
      if (index != 0) {
        return E_INVALIDARG;
      }

      device.AddRef();
      *item = &device;
      return S_OK;
    }

    fake_device_t &device;
  };

  class fake_device_enumerator_t final: public IMMDeviceEnumerator {
  public:
    explicit fake_device_enumerator_t(std::wstring id, std::wstring friendly_name = {}):
        device {std::move(id), std::move(friendly_name)},
        collection {device} {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **object) override {  // NOSONAR(cpp:S5008): required by the Windows COM interface
      *object = nullptr;
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
      return 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
      return 1;
    }

    HRESULT STDMETHODCALLTYPE EnumAudioEndpoints(EDataFlow flow, DWORD, IMMDeviceCollection **devices) override {
      if (FAILED(enumeration_status)) {
        return enumeration_status;
      }

      *devices = flow == eCapture && inputs ? inputs : &collection;
      (*devices)->AddRef();
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDefaultAudioEndpoint(EDataFlow flow, ERole role, IMMDevice **resolved_device) override {
      ++get_default_device_calls;
      EXPECT_EQ(flow, eRender);
      EXPECT_EQ(role, eConsole);
      if (default_lookup_failures > 0) {
        --default_lookup_failures;
        return E_FAIL;
      }
      if (!default_endpoint) {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
      }

      default_endpoint->AddRef();
      *resolved_device = default_endpoint;
      if (on_default_lookup) {
        on_default_lookup();
      }
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDevice(LPCWSTR device_id, IMMDevice **resolved_device) override {
      ++get_device_calls;
      last_requested_id = device_id;
      if (FAILED(get_device_status)) {
        return get_device_status;
      }
      if (last_requested_id != device.id) {
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
      }

      device.AddRef();
      *resolved_device = &device;
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE RegisterEndpointNotificationCallback(IMMNotificationClient *callback) override {
      notifications = callback;
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE UnregisterEndpointNotificationCallback(IMMNotificationClient *) override {
      notifications = nullptr;
      return S_OK;
    }

    fake_device_t device;
    fake_device_collection_t collection;
    IMMDeviceCollection *inputs = nullptr;  ///< Separate capture endpoints for microphone routing tests.
    IMMDevice *default_endpoint = &device;
    IMMNotificationClient *notifications = nullptr;
    std::function<void()> on_default_lookup;
    HRESULT enumeration_status = S_OK;
    HRESULT get_device_status = S_OK;
    int get_device_calls = 0;
    int get_default_device_calls = 0;
    int default_lookup_failures = 0;
    std::wstring last_requested_id;
  };

  /** @brief Simulate packet reads and WASAPI invalidation without opening audio hardware. */
  class fake_audio_capture_t final: public IAudioCaptureClient {
  public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **object) override {  // NOSONAR(cpp:S5008): required by the Windows COM interface
      *object = nullptr;
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
      return 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
      return 1;
    }

    HRESULT STDMETHODCALLTYPE GetBuffer(BYTE **, UINT32 *, DWORD *, UINT64 *, UINT64 *) override {
      return buffer_status;
    }

    HRESULT STDMETHODCALLTYPE ReleaseBuffer(UINT32) override {
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNextPacketSize(UINT32 *frames) override {
      *frames = packet_size;
      return packet_status;
    }

    UINT32 packet_size = 0;  ///< Frames reported in the next packet.
    HRESULT packet_status = S_OK;  ///< Status returned by GetNextPacketSize.
    HRESULT buffer_status = E_NOTIMPL;  ///< Status returned by GetBuffer.
  };
}  // namespace

TEST(WindowsAudioTest, EndpointResourcesReleaseExactlyOneReferenceAfterMove) {
  struct reference_t final: IUnknown {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override {
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
      return ++references;
    }

    ULONG STDMETHODCALLTYPE Release() override {
      return --references;
    }

    ULONG references = 1;
  } endpoint;

  static_assert(!std::is_copy_constructible_v<platf::prop_var_t>);
  {
    platf::com_ptr_t<IUnknown> reference {&endpoint};
    auto owner = std::move(reference);
    EXPECT_EQ(reference.get(), nullptr);
    EXPECT_EQ(owner.get(), &endpoint);
    platf::prop_var_t property;
    ASSERT_EQ(property.prop.vt, VT_EMPTY);
    property.prop.vt = VT_UNKNOWN;
    property.prop.punkVal = owner.release();
    EXPECT_EQ(endpoint.references, 1U);
  }
  EXPECT_EQ(endpoint.references, 0U);

  endpoint.AddRef();
  {
    platf::com_ptr_t<IUnknown> reference {&endpoint};
    auto owner = std::move(reference);
    EXPECT_EQ(owner.get(), &endpoint);
  }
  EXPECT_EQ(endpoint.references, 0U);

  platf::task_ptr_t<WCHAR> id {static_cast<WCHAR *>(CoTaskMemAlloc(sizeof(WCHAR)))};
  ASSERT_NE(id.get(), nullptr);
  *id = L'X';
  auto moved = std::move(id);
  EXPECT_EQ(id.get(), nullptr);
  EXPECT_EQ(*moved, L'X');
}

TEST(WindowsAudioTest, PreservesVirtualSpeakerFormatPreferenceAndChannelMasks) {
  constexpr DWORD stereo_mask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
  constexpr DWORD surround_back_mask = stereo_mask | SPEAKER_FRONT_CENTER | SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
  constexpr DWORD surround_side_mask = stereo_mask | SPEAKER_FRONT_CENTER | SPEAKER_LOW_FREQUENCY | SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
  constexpr DWORD surround71_mask = surround_back_mask | SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
  const std::array stereo_samples {
    std::tuple {32, 24, WAVE_FORMAT_PCM},
    std::tuple {24, 24, WAVE_FORMAT_PCM},
    std::tuple {16, 16, WAVE_FORMAT_PCM},
    std::tuple {32, 32, WAVE_FORMAT_IEEE_FLOAT},
    std::tuple {32, 32, WAVE_FORMAT_PCM},
  };
  const std::array surround_samples {
    stereo_samples[3],
    stereo_samples[4],
    stereo_samples[0],
    stereo_samples[1],
    stereo_samples[2],
  };

  for (WORD channels : {2, 6, 8}) {
    const auto formats = platf::audio::tests::virtual_sink_waveformats(channels);
    const auto &samples = channels == 2 ? stereo_samples : surround_samples;
    ASSERT_EQ(formats.size(), channels == 6 ? 10 : 5);
    for (std::size_t i = 0; i < formats.size(); ++i) {
      const auto &[storage_bits, valid_bits, subformat] = samples[channels == 6 ? i / 2 : i];
      const auto &format = formats[i];
      EXPECT_EQ(format.Format.wFormatTag, WAVE_FORMAT_EXTENSIBLE);
      EXPECT_EQ(format.Format.nChannels, channels);
      EXPECT_EQ(format.Format.nSamplesPerSec, 48000);
      EXPECT_EQ(format.Format.wBitsPerSample, storage_bits);
      EXPECT_EQ(format.Samples.wValidBitsPerSample, valid_bits);
      EXPECT_EQ(format.SubFormat.Data1, subformat);
      EXPECT_TRUE(IsEqualGUID(format.SubFormat, subformat == WAVE_FORMAT_PCM ? KSDATAFORMAT_SUBTYPE_PCM : KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
      EXPECT_EQ(format.Format.cbSize, sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX));
      EXPECT_EQ(format.Format.nBlockAlign, channels * storage_bits / 8);
      EXPECT_EQ(format.Format.nAvgBytesPerSec, 48000 * format.Format.nBlockAlign);
      const auto layout = channels == 2 ? "2.0" : channels == 8 ? "7.1" :
                                                i % 2           ? "5.1 (sidespeakers)" :
                                                                  "5.1";
      const std::string tag = subformat == WAVE_FORMAT_PCM ? "S" : "F";
      EXPECT_EQ(platf::audio::tests::describe_waveformat(format), tag + std::to_string(valid_bits) + " 48000 " + layout);
      EXPECT_EQ(format.dwChannelMask, channels == 2 ? stereo_mask : channels == 8 ? surround71_mask :
                                                                  i % 2 == 0      ? surround_back_mask :
                                                                                    surround_side_mask);
    }
  }
  WAVEFORMATEXTENSIBLE unknown {};
  unknown.Format.nChannels = 4;
  EXPECT_EQ(platf::audio::tests::describe_waveformat(unknown), "UNKNOWN0 0 4 channels (unrecognized)");
  for (WORD count : {0, 1, 3, 4, 5, 7, 9, 65535}) {
    EXPECT_TRUE(platf::audio::tests::virtual_sink_waveformats(count).empty());
  }
}

TEST(WindowsAudioTest, AssignedSinkTakesPriorityOverConfiguredSink) {
  fake_device_enumerator_t enumerator {L"assigned-id"};

  EXPECT_FALSE(platf::audio::tests::microphone_available("assigned-id", "configured-id", &enumerator));
  EXPECT_EQ(enumerator.get_device_calls, 1);
  EXPECT_EQ(enumerator.last_requested_id, L"assigned-id");
}

TEST(WindowsAudioTest, ConfiguredSinkIsUsedWhenNoSinkWasAssigned) {
  fake_device_enumerator_t enumerator {L"configured-id"};

  EXPECT_FALSE(platf::audio::tests::microphone_available({}, "configured-id", &enumerator));
  EXPECT_EQ(enumerator.get_device_calls, 1);
  EXPECT_EQ(enumerator.last_requested_id, L"configured-id");
}

TEST(WindowsAudioTest, DefaultDeviceIsUsedWhenNoSinkWasRequested) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};

  platf::audio::tests::microphone_available({}, {}, &enumerator);
  EXPECT_EQ(enumerator.get_device_calls, 0);
}

/**
 * @brief Preserve global audio configuration while exercising capture-only mode.
 */
class ExternalAudioTest: public testing::Test {
protected:
  void SetUp() override {
    previous = config::audio;
    config::audio.external_audio = true;
    config::audio.sink = "configured-id";
    config::audio.virtual_sink = "ignored-virtual-sink";
    policy_requests = 0;
    enumerator_requests = 0;
    enumerator_status = S_OK;
  }

  void TearDown() override {
    config::audio = previous;
  }

  /**
   * @brief Get the number of policy activation requests.
   * @return Requests observed by the test factory.
   */
  static int policy_request_count() {
    return policy_requests;
  }

  /**
   * @brief Get the number of endpoint enumeration activation requests.
   * @return Requests observed by the test factory.
   */
  static int enumerator_request_count() {
    return enumerator_requests;
  }

  /**
   * @brief Simulate failure to initialize endpoint enumeration.
   */
  static void fail_enumerator_initialization() {
    enumerator_status = E_FAIL;
  }

  /**
   * @brief Supply endpoint enumeration while simulating an unavailable policy interface.
   * @param class_id Requested COM class.
   * @param outer Unused aggregation pointer.
   * @param context Unused activation context.
   * @param interface_id Unused interface identifier.
   * @param object Receives the enumerator on success.
   * @return Simulated COM activation status.
   */
  static HRESULT WINAPI create_capture_interface(REFCLSID class_id, [[maybe_unused]] LPUNKNOWN outer, [[maybe_unused]] DWORD context, [[maybe_unused]] REFIID interface_id, LPVOID *object) {
    *object = nullptr;
    if (class_id != CLSID_MMDeviceEnumerator) {
      ++policy_requests;
      return REGDB_E_CLASSNOTREG;
    }
    ++enumerator_requests;
    if (FAILED(enumerator_status)) {
      return enumerator_status;
    }
    static fake_device_enumerator_t enumerator {L"configured-id"};
    enumerator.AddRef();
    *object = static_cast<IMMDeviceEnumerator *>(&enumerator);
    return S_OK;
  }

private:
  config::audio_t previous;  ///< Configuration restored after each test.
  inline static int policy_requests = 0;  ///< Requests for the unavailable policy interface.
  inline static int enumerator_requests = 0;  ///< Requests for endpoint enumeration.
  inline static HRESULT enumerator_status = S_OK;  ///< Simulated enumeration initialization result.
};

TEST_F(ExternalAudioTest, InitializesWithoutPolicyInterface) {
  EXPECT_EQ(platf::audio::tests::initialize_audio_control(&create_capture_interface), 0);
  EXPECT_EQ(policy_request_count(), 0);
  EXPECT_EQ(enumerator_request_count(), 1);
}

TEST_F(ExternalAudioTest, InitializationRequiresEndpointEnumerator) {
  fail_enumerator_initialization();
  EXPECT_NE(platf::audio::tests::initialize_audio_control(&create_capture_interface), 0);
  EXPECT_EQ(policy_request_count(), 0);
  EXPECT_EQ(enumerator_request_count(), 1);
}

TEST_F(ExternalAudioTest, DisabledModeStillRequiresPolicyInterface) {
  config::audio.external_audio = false;
  EXPECT_NE(platf::audio::tests::initialize_audio_control(&create_capture_interface), 0);
  EXPECT_EQ(policy_request_count(), 1);
  EXPECT_EQ(enumerator_request_count(), 0);
}

TEST_F(ExternalAudioTest, RequiresExplicitSink) {
  config::audio.sink.clear();
  EXPECT_EXIT(std::exit(platf::audio::tests::configured_sink_info() ? 1 : 0), testing::ExitedWithCode(0), "");
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  EXPECT_FALSE(platf::audio::tests::microphone_available({}, {}, &enumerator));
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
  EXPECT_EQ(enumerator.get_device_calls, 0);
}

TEST_F(ExternalAudioTest, SkipsDefaultAndVirtualDeviceDiscovery) {
  EXPECT_EXIT(
    {
      const auto sinks = platf::audio::tests::configured_sink_info();
      std::exit(sinks && sinks->host == "configured-id" && !sinks->null ? 0 : 1);
    },
    testing::ExitedWithCode(0),
    ""
  );
}

TEST_F(ExternalAudioTest, SinkChangesDoNotAccessPolicyOrFormatInterfaces) {
  EXPECT_EXIT(std::exit(platf::audio::tests::set_external_sink("virtual-Stereoendpoint-id")), testing::ExitedWithCode(0), "");
  EXPECT_EXIT(std::exit(platf::audio::tests::set_external_sink("other-endpoint")), testing::ExitedWithCode(0), "");
}

TEST_F(ExternalAudioTest, ConfiguredSinkWinsOverAssignedSink) {
  fake_device_enumerator_t enumerator {L"configured-id"};
  EXPECT_FALSE(platf::audio::tests::microphone_available("virtual-Stereoother-id", "configured-id", &enumerator));
  EXPECT_EQ(enumerator.last_requested_id, L"configured-id");
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
}

TEST_F(ExternalAudioTest, MissingSinkDoesNotFallBackToDefault) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  EXPECT_FALSE(platf::audio::tests::microphone_available({}, "missing-id", &enumerator));
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
}

TEST_F(ExternalAudioTest, DisconnectedSinkDoesNotFallBackToDefault) {
  fake_device_enumerator_t enumerator {L"configured-id"};
  enumerator.device.state = DEVICE_STATE_UNPLUGGED;
  EXPECT_FALSE(platf::audio::tests::microphone_available({}, "configured-id", &enumerator));
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
}

TEST_F(ExternalAudioTest, DisabledModePreservesAssignedSinkPriority) {
  config::audio.external_audio = false;
  fake_device_enumerator_t enumerator {L"assigned-id"};
  EXPECT_FALSE(platf::audio::tests::microphone_available("assigned-id", "configured-id", &enumerator));
  EXPECT_EQ(enumerator.last_requested_id, L"assigned-id");
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
}

TEST_F(ExternalAudioTest, DisabledModePreservesDefaultFallback) {
  config::audio.external_audio = false;
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  EXPECT_TRUE(platf::audio::tests::capture_follows_default_device(&enumerator, nullptr));
  EXPECT_EQ(enumerator.get_default_device_calls, 1);
  EXPECT_EQ(enumerator.get_device_calls, 0);
}

TEST_F(ExternalAudioTest, ReactivatedSinkCanBeResolvedAgain) {
  fake_device_enumerator_t enumerator {L"configured-id"};
  enumerator.device.state = DEVICE_STATE_UNPLUGGED;
  EXPECT_FALSE(platf::audio::tests::sink_device_available("configured-id", &enumerator));
  enumerator.device.state = DEVICE_STATE_ACTIVE;
  EXPECT_TRUE(platf::audio::tests::sink_device_available("configured-id", &enumerator));
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
}

TEST(WindowsAudioTest, DefaultCaptureSelectsDefaultEndpoint) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};

  EXPECT_TRUE(platf::audio::tests::capture_follows_default_device(&enumerator, nullptr));
  EXPECT_EQ(enumerator.get_default_device_calls, 1);
}

TEST(WindowsAudioTest, PinnedCaptureKeepsExplicitEndpoint) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};

  EXPECT_FALSE(platf::audio::tests::capture_follows_default_device(&enumerator, &enumerator.device));
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
}

TEST(WindowsAudioTest, MicrophoneRejectsUnresolvedSink) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};

  EXPECT_FALSE(platf::audio::tests::microphone_available("unknown", {}, &enumerator));
  EXPECT_EQ(enumerator.get_device_calls, 0);
}

TEST(WindowsAudioTest, ResolvesVirtualSinkDescriptorToActiveEndpoint) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};

  EXPECT_TRUE(platf::audio::tests::sink_device_available("virtual-Stereoendpoint-id", &enumerator));
  EXPECT_EQ(enumerator.get_device_calls, 1);
  EXPECT_EQ(enumerator.last_requested_id, L"endpoint-id");
}

TEST(WindowsAudioTest, ResolvesDeviceIdentifiersAndFriendlyNames) {
  fake_device_enumerator_t id_enumerator {L"endpoint-id"};
  EXPECT_TRUE(platf::audio::tests::sink_device_available("endpoint-id", &id_enumerator));
  EXPECT_EQ(id_enumerator.get_device_calls, 1);
  EXPECT_EQ(id_enumerator.last_requested_id, L"endpoint-id");

  fake_device_enumerator_t name_enumerator {L"endpoint-id", L"Friendly Endpoint"};
  EXPECT_TRUE(platf::audio::tests::sink_device_available("Friendly Endpoint", &name_enumerator));
  EXPECT_EQ(name_enumerator.get_device_calls, 1);
  EXPECT_EQ(name_enumerator.last_requested_id, L"endpoint-id");
}

TEST(WindowsAudioTest, RejectsUnknownOrUnenumerableSinks) {
  fake_device_enumerator_t unknown_enumerator {L"endpoint-id"};
  EXPECT_FALSE(platf::audio::tests::sink_device_available("unknown", &unknown_enumerator));
  EXPECT_EQ(unknown_enumerator.get_device_calls, 0);

  fake_device_enumerator_t failed_enumerator {L"endpoint-id"};
  failed_enumerator.enumeration_status = E_FAIL;
  EXPECT_FALSE(platf::audio::tests::sink_device_available("endpoint-id", &failed_enumerator));
  EXPECT_EQ(failed_enumerator.get_device_calls, 0);
}

TEST(WindowsAudioTest, RejectsUnavailableResolvedEndpoints) {
  fake_device_enumerator_t missing_enumerator {L"endpoint-id"};
  missing_enumerator.get_device_status = E_FAIL;
  EXPECT_FALSE(platf::audio::tests::sink_device_available("virtual-Stereoendpoint-id", &missing_enumerator));

  fake_device_enumerator_t state_failure_enumerator {L"endpoint-id"};
  state_failure_enumerator.device.state_status = E_FAIL;
  EXPECT_FALSE(platf::audio::tests::sink_device_available("virtual-Stereoendpoint-id", &state_failure_enumerator));

  fake_device_enumerator_t inactive_enumerator {L"endpoint-id"};
  inactive_enumerator.device.state = DEVICE_STATE_DISABLED;
  EXPECT_FALSE(platf::audio::tests::sink_device_available("virtual-Stereoendpoint-id", &inactive_enumerator));
}

TEST(WindowsAudioTest, DefaultCaptureIgnoresNotificationsForOtherRolesAndFlows) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, nullptr, &capture, [](auto &notifications) {
    notifications.OnDefaultDeviceChanged(eRender, eCommunications, L"other-id");
    notifications.OnDefaultDeviceChanged(eRender, eMultimedia, L"other-id");
    notifications.OnDefaultDeviceChanged(eCapture, eConsole, L"other-id");
  });
  EXPECT_EQ(result, platf::capture_e::timeout);
  EXPECT_EQ(enumerator.get_default_device_calls, 1);
}

TEST(WindowsAudioTest, DefaultCaptureIgnoresDuplicateAndSupersededNotifications) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_device_t same_endpoint {L"endpoint-id", {}};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, nullptr, &capture, [&](auto &notifications) {
    enumerator.default_endpoint = &same_endpoint;
    notifications.OnDefaultDeviceChanged(eRender, eConsole, L"endpoint-id");
    notifications.OnDefaultDeviceChanged(eRender, eConsole, L"other-id");
  });
  EXPECT_EQ(result, platf::capture_e::timeout);
  EXPECT_EQ(enumerator.get_default_device_calls, 2);
}

TEST(WindowsAudioTest, DefaultCaptureReinitializesWhenTheConsoleEndpointChanges) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_device_t new_endpoint {L"new-id", {}};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, nullptr, &capture, [&](auto &notifications) {
    enumerator.default_endpoint = &new_endpoint;
    notifications.OnDefaultDeviceChanged(eRender, eConsole, L"new-id");
  });
  EXPECT_EQ(result, platf::capture_e::reinit);
}

TEST(WindowsAudioTest, DefaultCaptureKeepsTheNotificationReceivedWhileSelectingAnEndpoint) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_device_t new_endpoint {L"new-id", {}};
  fake_audio_capture_t capture;
  enumerator.on_default_lookup = [&] {
    if (enumerator.get_default_device_calls == 1) {
      enumerator.default_endpoint = &new_endpoint;
      ASSERT_NE(enumerator.notifications, nullptr);
      enumerator.notifications->OnDefaultDeviceChanged(eRender, eConsole, L"new-id");
    }
  };
  EXPECT_EQ(platf::audio::tests::sample_with_endpoint_notifications(&enumerator, nullptr, &capture), platf::capture_e::reinit);
  EXPECT_EQ(enumerator.get_default_device_calls, 2);
}

TEST(WindowsAudioTest, DefaultCaptureRetriesFailedDefaultLookupsWithoutANewNotification) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_device_t new_endpoint {L"new-id", {}};
  enumerator.on_default_lookup = [&] {
    if (enumerator.get_default_device_calls == 1) {
      enumerator.default_endpoint = &new_endpoint;
      enumerator.default_lookup_failures = 7;
      ASSERT_NE(enumerator.notifications, nullptr);
      enumerator.notifications->OnDefaultDeviceChanged(eRender, eConsole, L"new-id");
    }
  };

  const std::vector times {0ms, 49ms, 50ms, 149ms, 150ms, 350ms, 750ms, 1550ms, 2550ms, 3549ms, 3550ms, 5000ms};
  std::vector<bool> expected(times.size(), false);
  expected[10] = true;
  EXPECT_EQ(platf::audio::tests::check_default_endpoint_changes(&enumerator, times), expected);
  EXPECT_EQ(enumerator.get_default_device_calls, 9);
}

TEST(WindowsAudioTest, DefaultCaptureRetriesReadingTheCapturedEndpointIdWithoutANewNotification) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_device_t new_endpoint {L"new-id", {}};
  enumerator.device.get_id_failures = 2;
  enumerator.on_default_lookup = [&] {
    if (enumerator.get_default_device_calls == 1) {
      enumerator.default_endpoint = &new_endpoint;
      ASSERT_NE(enumerator.notifications, nullptr);
      enumerator.notifications->OnDefaultDeviceChanged(eRender, eConsole, L"new-id");
    }
  };

  const std::vector<bool> expected {false, false, true, false};
  EXPECT_EQ(platf::audio::tests::check_default_endpoint_changes(&enumerator, {0ms, 49ms, 50ms, 500ms}), expected);
  EXPECT_EQ(enumerator.device.get_id_calls, 3);
  EXPECT_EQ(enumerator.get_default_device_calls, 3);
}

TEST(WindowsAudioTest, DefaultCaptureStopsRetryingOnceTheDefaultIdMatches) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_device_t same_endpoint {L"endpoint-id", {}};
  same_endpoint.get_id_failures = 1;
  enumerator.on_default_lookup = [&] {
    if (enumerator.get_default_device_calls == 1) {
      enumerator.default_endpoint = &same_endpoint;
      ASSERT_NE(enumerator.notifications, nullptr);
      enumerator.notifications->OnDefaultDeviceChanged(eRender, eConsole, L"endpoint-id");
    }
  };

  const std::vector<bool> expected {false, false, false, false};
  EXPECT_EQ(platf::audio::tests::check_default_endpoint_changes(&enumerator, {0ms, 49ms, 50ms, 500ms}), expected);
  EXPECT_EQ(same_endpoint.get_id_calls, 2);
  EXPECT_EQ(enumerator.get_default_device_calls, 3);
}

TEST(WindowsAudioTest, DefaultCaptureReinitializesWhenNoDefaultEndpointRemains) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, nullptr, &capture, [&](auto &notifications) {
    enumerator.default_endpoint = nullptr;
    notifications.OnDefaultDeviceChanged(eRender, eConsole, nullptr);
  });
  EXPECT_EQ(result, platf::capture_e::reinit);
}

TEST(WindowsAudioTest, PinnedCaptureKeepsItsEndpointWhenTheDefaultDisappears) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, &enumerator.device, &capture, [&](auto &notifications) {
    enumerator.default_endpoint = nullptr;
    notifications.OnDefaultDeviceChanged(eRender, eConsole, nullptr);
  });
  EXPECT_EQ(result, platf::capture_e::timeout);
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
}

TEST(WindowsAudioTest, VirtualCaptureRespectsUserDefaultSwitch) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_device_t new_endpoint {L"new-id", {}};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, &enumerator.device, &capture, [&](auto &notifications) {
    enumerator.default_endpoint = &new_endpoint;
    notifications.OnDefaultDeviceChanged(eRender, eConsole, L"new-id");
  });
  EXPECT_EQ(result, platf::capture_e::timeout);
  EXPECT_EQ(enumerator.get_default_device_calls, 0);
}

TEST(WindowsAudioTest, ExitMuteOnlyWritesWhenRequestedAndTargetsCurrentDefault) {
  fake_device_enumerator_t enumerator {L"former-default"};
  fake_device_t current {L"current-default", {}};
  enumerator.default_endpoint = &current;
  for (BOOL prior : {FALSE, TRUE}) {
    current.volume.muted = prior;
    ASSERT_TRUE(platf::audio::tests::finish_test_capture(&enumerator, false));
    EXPECT_EQ(current.volume.muted, prior);
    EXPECT_EQ(current.volume.writes, 0U);
  }
  current.volume.muted = FALSE;
  ASSERT_TRUE(platf::audio::tests::finish_test_capture(&enumerator, true));
  EXPECT_TRUE(current.volume.muted);
  EXPECT_EQ(current.volume.writes, 1U);
  EXPECT_EQ(enumerator.device.volume.writes, 0U);
}

TEST_F(ExternalAudioTest, LeavesMicrophoneDefaultsToExternalRouter) {
  EXPECT_FALSE(platf::audio::route_microphone());
}

TEST(WindowsAudioTest, MicrophoneSelectsRecordingIdOnlyWithBothCableEndpoints) {
  fake_device_enumerator_t devices {L"playback-id", L"CABLE Input"};
  fake_device_t mic {L"recording-id", L"CABLE Output"};
  fake_device_collection_t inputs {mic};
  devices.inputs = &inputs;
  EXPECT_TRUE(stream::assist::cable_capture_id(&devices).empty());
  mic.properties.adapter = L"VB-Audio Virtual Cable";
  EXPECT_TRUE(stream::assist::cable_capture_id(&devices).empty());
  devices.device.properties.adapter = mic.properties.adapter;
  mic.get_id_failures = 1;
  EXPECT_TRUE(stream::assist::cable_capture_id(&devices).empty());
  EXPECT_EQ(stream::assist::cable_capture_id(&devices), L"recording-id");
  EXPECT_EQ(devices.device.get_id_calls, 0);
  devices.enumeration_status = E_FAIL;
  EXPECT_TRUE(stream::assist::cable_capture_id(&devices).empty());
}

TEST(WindowsAudioTest, MicrophoneDefaultsAreSharedUntilTheLastStreamAndRespectManualChanges) {
  platf::audio::microphone_routes_t<3> routes;
  std::array<std::wstring, 3> devices {L"headset", L"desk", L"calls"};
  auto read = [&](auto role) {
    return devices[role];
  };
  auto write = [&](auto role, const auto &id) {
    devices[role] = id;
    return true;
  };
  auto retry = [] {
    ADD_FAILURE() << "No retry expected";
  };
  ASSERT_TRUE(routes.connect(L"cable", read, write));
  EXPECT_EQ(devices, (std::array<std::wstring, 3> {L"cable", L"cable", L"cable"}));
  devices[1] = L"manual";
  ASSERT_TRUE(routes.connect(L"cable", read, write));
  EXPECT_TRUE(routes.disconnect(read, write, retry));
  EXPECT_EQ(devices, (std::array<std::wstring, 3> {L"cable", L"manual", L"cable"}));
  EXPECT_TRUE(routes.disconnect(read, write, retry));
  EXPECT_EQ(devices, (std::array<std::wstring, 3> {L"headset", L"manual", L"calls"}));
  EXPECT_TRUE(routes.disconnect(read, write, retry));
}

TEST(WindowsAudioTest, MissingMicrophoneOrPartialSwitchLeavesOriginalRolesIntact) {
  platf::audio::microphone_routes_t<3> routes;
  std::array<std::wstring, 3> devices {L"desk", L"", L"cable"};
  auto read = [&](auto role) {
    return devices[role];
  };
  int writes = 0;
  auto write = [&](auto role, const auto &id) {
    ++writes;
    if (role == 1) {
      return false;
    }
    devices[role] = id;
    return true;
  };
  EXPECT_FALSE(routes.connect(L"", read, write));
  EXPECT_FALSE(routes.connect(L"cable", read, write));
  EXPECT_EQ(writes, 0);
  devices[1] = L"calls";
  EXPECT_FALSE(routes.connect(L"cable", read, write));
  EXPECT_EQ(writes, 3);
  EXPECT_EQ(devices, (std::array<std::wstring, 3> {L"desk", L"calls", L"cable"}));
}

TEST(WindowsAudioTest, MicrophoneRecoveryRetriesAndPreservesTheOriginalAcrossReconnects) {
  platf::audio::microphone_routes_t<1> routes;
  std::wstring device = L"desk";
  auto read = [&](auto) {
    return device;
  };
  bool available = true;
  auto write = [&](auto, const auto &id) {
    if (!available) {
      return false;
    }
    device = id;
    return true;
  };
  ASSERT_TRUE(routes.connect(L"cable", read, write));
  available = false;
  int retries = 0;
  EXPECT_FALSE(routes.disconnect(read, write, [&] {
    ++retries;
  }));
  EXPECT_EQ(retries, 2);
  EXPECT_FALSE(routes.connect(L"cable", read, write));
  available = true;
  ASSERT_TRUE(routes.connect(L"cable", read, write));
  available = false;
  EXPECT_TRUE(routes.disconnect(read, write, [&] {
    available = true;
  }));
  EXPECT_EQ(device, L"desk");
}

TEST(WindowsAudioTest, ExitRestoresDistinctRolesAndKeepsUserSwitch) {
  std::array<std::wstring, 3> devices {L"speakers", L"headphones", L"headset"};
  platf::audio::default_routes_t<3> routes;
  auto read = [&](auto role) {
    return devices[role];
  };
  auto write = [&](auto role, const auto &id) {
    devices[role] = id;
    return true;
  };
  ASSERT_TRUE(routes.assign(L"virtual", read, write));
  devices[1] = L"new device";
  EXPECT_TRUE(routes.restore(read, write));
  EXPECT_EQ(devices, (std::array<std::wstring, 3> {L"speakers", L"new device", L"headset"}));
}

TEST(WindowsAudioTest, FailedAssignmentOnlyRestoresOwnedRolesAndRetriesMissingOutput) {
  std::array<std::wstring, 3> devices {L"speaker", L"headset", L"virtual"};
  platf::audio::default_routes_t<3> routes;
  auto read = [&](auto role) {
    return devices[role];
  };
  bool available = true;
  auto write = [&](auto role, const auto &id) {
    EXPECT_NE(role, 2U);
    if (!available || role == 1) {
      return false;
    }
    devices[role] = id;
    return true;
  };
  ASSERT_FALSE(routes.assign(L"virtual", read, write));
  available = false;
  EXPECT_FALSE(routes.restore(read, write));
  devices[0].clear();
  EXPECT_FALSE(routes.restore(read, write));
  devices[0] = L"virtual";
  available = true;
  EXPECT_TRUE(routes.restore(read, write));
  EXPECT_EQ(devices[0], L"speaker");
}

TEST(WindowsAudioTest, UnrelatedEndpointRemovalKeepsCaptureRunning) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, &enumerator.device, &capture, [](auto &notifications) {
    notifications.OnDeviceRemoved(L"other-id");
  });
  EXPECT_EQ(result, platf::capture_e::timeout);
  EXPECT_EQ(enumerator.device.get_state_calls, 1);
}

TEST(WindowsAudioTest, PinnedCaptureReinitializesWhenItsEndpointIsRemoved) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, &enumerator.device, &capture, [&](auto &notifications) {
    enumerator.device.state_status = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    notifications.OnDeviceRemoved(L"endpoint-id");
  });
  EXPECT_EQ(result, platf::capture_e::reinit);
}

TEST(WindowsAudioTest, PinnedCaptureReinitializesWhenItsEndpointIsDeactivated) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_audio_capture_t capture;
  const auto result = platf::audio::tests::sample_with_endpoint_notifications(&enumerator, &enumerator.device, &capture, [&](auto &notifications) {
    enumerator.device.state = DEVICE_STATE_UNPLUGGED;
    notifications.OnDeviceStateChanged(L"endpoint-id", DEVICE_STATE_UNPLUGGED);
  });
  EXPECT_EQ(result, platf::capture_e::reinit);
}

TEST(WindowsAudioTest, WasapiInvalidationWithoutAnAudioSignalStillReinitializes) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_audio_capture_t capture;
  capture.packet_status = AUDCLNT_E_DEVICE_INVALIDATED;
  EXPECT_EQ(platf::audio::tests::sample_with_endpoint_notifications(&enumerator, &enumerator.device, &capture), platf::capture_e::reinit);
}

TEST(WindowsAudioTest, WasapiInvalidationWhileReadingAPacketStillReinitializes) {
  fake_device_enumerator_t enumerator {L"endpoint-id"};
  fake_audio_capture_t capture;
  capture.packet_size = 1;
  capture.buffer_status = AUDCLNT_E_DEVICE_INVALIDATED;
  EXPECT_EQ(platf::audio::tests::sample_with_endpoint_notifications(&enumerator, &enumerator.device, &capture), platf::capture_e::reinit);
}
#endif
