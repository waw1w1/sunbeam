<div align="center">
  <p><strong>English</strong> · <a href="README.zh-CN.md">简体中文</a></p>
  <img src="sunshine.svg" width="112" alt="Sunbeam logo">
  <h1>Sunbeam</h1>
  <p><strong>Stream games and your Windows desktop to your phone, tablet, or TV.</strong></p>
  <p>
    <img src="https://img.shields.io/badge/Windows-x64-0969DA" alt="Windows x64">
    <img src="https://img.shields.io/badge/Client-Moonbeam-ED8911" alt="Client Moonbeam">
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0--only-F5B625" alt="GPL-3.0-only"></a>
  </p>
  <p>
    <a href="https://github.com/waw1w1/sunbeam/releases"><strong>Download Sunbeam</strong></a> ·
    <a href="https://github.com/waw1w1/moonbeam-android/releases">Download Moonbeam Android</a> ·
    <a href="#quick-start">Quick start</a> ·
    <a href="#ddns">Dynamic DNS</a> ·
    <a href="https://github.com/waw1w1/sunbeam/issues">Report an issue</a>
  </p>
</div>

Sunbeam is an independently maintained fork of [Sunshine](https://github.com/SunshineStream/Sunshine), an open-source game streaming host for Windows.

**[ddns-go is built in](#ddns).** When your home IP address changes, Sunbeam can update your DNS records automatically. Keep using the same hostname to connect from outside your home network.

> **Client requirement:** Install [Moonbeam Android](https://github.com/waw1w1/moonbeam-android) on your phone, tablet, or Android TV to control Super Screen, request video retransmissions, view diagnostics from both devices, and mute the PC on disconnect. Standard Moonlight clients support basic streaming.

## Quick start

1. **Install Sunbeam on your PC.** Choose the full Windows x64 installer (`.exe`) on the [releases page](https://github.com/waw1w1/sunbeam/releases). Look for a release that bundles both the virtual display and HID drivers to install them in one step, even offline.
2. **Set up your account.** Open the [Sunbeam web interface](https://localhost:47990) on the host PC and create a username and password.
3. **Find your PC in Moonbeam.** For the first connection, put both devices on the same local network. Select your PC in Moonbeam or enter its local IP address if it doesn’t appear automatically.
4. **Pair and stream.** Enter the PIN shown in Moonbeam on the **PIN** page in Sunbeam. Once paired, select your desktop or a game in Moonbeam.

> Upgrading an existing installation? You can keep your settings and paired devices. For compatibility, the executable is still named `sunshine.exe` and the Windows service ID is still `SunshineService`. Windows displays the service as **Sunbeam Service**.

## Features

### 🖥️ Super Screen

Super Screen requires the MttVDD virtual display driver. When enabled, Sunbeam creates a virtual display for the stream. For example, you can use a 4:3 desktop on a 4:3 tablet even when your PC has a 16:9 monitor.

- Match the host display or the client screen, or choose a custom resolution and refresh rate.
- Super Screen follows Moonbeam’s HDR setting. Reconnect after changing it. Sunbeam switches HDR only on the dedicated virtual display and streams HDR10 over AV1 or HEVC when supported, with SDR fallback.
- After a successful switch, Windows sends the desktop only to the virtual display. When you disconnect, Sunbeam tries to restore the original display layout.
- After pairing, open **More → Super Screen** in Moonbeam’s host menu. During a stream, tap the floating button and choose **Display → Super Screen** to switch modes.

You can set the desktop resolution and video resolution independently. If you change the desktop refresh rate during a session, reconnect to negotiate a new target video frame rate.

### ⌨️ Virtual HID keyboard and mouse

With the VHF driver installed and keyboard and mouse input enabled, Sunbeam tries to send standard keystrokes, relative mouse movement, button clicks, and horizontal and vertical scrolling through virtual HID devices. It falls back to the existing input path if the driver is unavailable. Unicode text and native touch input continue to use their existing paths.

### 📶 Streaming on unreliable networks

Open **Configuration → Weak Network Optimization** in the web interface to control packet pacing and automatic error correction independently.

| Feature | How it works |
| --- | --- |
| Packet Pacing | Spreads video packets over time to reduce traffic spikes during large scene changes. Enabled by default. |
| Automatic FEC | Adjusts redundancy based on missing packets, retransmission requests, and sender load. Disabled by default. When enabled, it overrides the manual FEC percentage. With compatible Moonbeam Android feedback, repeated recovery failures can temporarily lower the native NVENC bitrate to free bandwidth for recovery. Other encoders retain their configured target. |
| On-demand retransmission | Moonbeam reports missing packets. Sunbeam resends them when bandwidth and timing allow. |
| Bandwidth management | With automatic FEC enabled, video, parity, and retransmissions share a budget based on the target video bitrate to limit the impact of repairs on upcoming frames. |
| Live updates | Advanced users can replace `config/stream.live` during a stream. Validated changes can take effect on subsequent frames. See [live stream modules](docs/live_stream_modules.md). |

On Windows, **Configuration → NVIDIA NVENC Encoder → Save bandwidth on static screens** is optional. Leave **Minimum FPS Target** at 0. The host sends changed pictures immediately and skips identical pictures after text has sharpened. With decoder confirmation from Moonbeam, a still screen can pause video entirely. Audio and control traffic continue. Low frame rates and long video gaps are expected while the screen is still.

Enable **Send desktop changes losslessly** for unscaled, unrotated desktops. SDR works with Moonbeam Android 12.2.31 or later, including 10-bit SDR video. HDR10 requires Sunbeam 0.0.21 and Moonbeam Android 12.2.46 or later, with a native HDR overlay on the device. Other receivers keep full HDR video and static frame skipping.

In the host's `Moonbeam local updates` log, `patches` counts selected drawings and `applied` counts confirmed draws. The static saver's `local` counter measures small changes still sent as video. Moonbeam can pin the incoming bitrate on the stream. Starting with 12.2.32, the video and local update rates are counted separately and can reach zero when the desktop is still.

With 12.2.33 or later, Sunbeam checks each changed image against recent video costs, available bandwidth and renderer feedback. A large flat area may need just one fill command. A moving shape can reuse pixels the phone confirmed displaying. Complex motion, detail refinement and recovery can use normal video with the original settings. Compatible 4:2:0 desktops can convert just the changed regions while keeping the same video stream. AV1 can also omit zero padding from the final data packet. Older clients retain single-packet updates. See [local update negotiation](docs/configuration.md#nvenc_local_updates).

Open **Troubleshooting → Stream diagnostics** to review capture, encoding, and transmission times on the PC. With a Moonbeam Android build that reports diagnostics, you can also compare packet arrivals and frame submissions over the same time window. Client frame loss and network packet loss measure different things.

<a id="ddns"></a>

### 🌐 Dynamic DNS

Under **Configuration → DDNS Go**, select your DNS provider and enter your credentials and hostname. Sunbeam updates the DNS record when your public IP changes, so you can keep using the same hostname in Moonbeam.

- If all addresses come from local network adapters, enable **Update on IP change**. Sunbeam checks at startup and one second after the last address change notification. The updater exits after each check.
- Turn this option off or use a public IP service to check at the configured interval.

DDNS does not open ports or bypass carrier-grade NAT. For IPv6 streaming, enable both address families under **Configuration → Network** and make sure the client network supports IPv6.

### Phone microphone and automatic keyboard

These features work independently with a compatible Moonbeam Android client and an encrypted control channel.

- **Phone microphone.** Run the full Windows x64 installer. It includes standard VB-CABLE and skips installation if the driver is already registered. Restart Windows after first installing the driver. Set your voice app to the **system default** microphone and keep your usual speakers or headphones. Sunbeam temporarily selects **CABLE Output** for Windows recording and communications during streaming. Enable the microphone in Moonbeam and grant recording permission to send your voice to **CABLE Input**. Muting the phone keeps the cable selected. The last disconnect restores previous defaults and respects manual changes. External audio management or an unavailable cable endpoint disables automatic switching.
- **Automatic keyboard.** Allow keyboard input on the host and enable the automatic keyboard in Moonbeam. Tap an editable field to bring up the keyboard. Moonbeam shifts the picture up as needed. Sunbeam reports the relative height of the bottom of the caret or field without reading its text. Use the manual keyboard for games or custom controls that Windows cannot identify.
- **Physical keyboards.** Moonbeam Android pauses automatic keyboard display and screen movement while a physical keyboard is available on the phone or tablet. On supported OPPO tablets, version 12.2.44 lets the input method handle direct screen taps on text fields when the cover may be folded back. If the keyboard stays hidden, check the last tap in the input panel or enable the soft keyboard preference. This override lasts for the current stream and ends when you type on the physical keyboard.

> [VB-CABLE](https://www.vb-cable.com/) by VB-Audio is donationware. [Contributions are welcome](https://vb-audio.com/Cable/). See the [licensing terms](https://vb-audio.com/Services/licensing.htm) for professional deployments. Uninstalling Sunbeam keeps this shared driver. To remove it separately, use Windows Installed Apps and restart. A copy of the original installer and license is in `drivers/VB-CABLE`.

### 🔇 Mute the PC on disconnect

Enable **Mute the PC when streaming ends** in Moonbeam. When the last audio capture session ends, Sunbeam follows that session’s preference and attempts to mute the default Windows playback device after restoring audio routing. It skips this step when external audio management is enabled.

## Client compatibility

Standard Moonlight clients support basic streaming. For remote Super Screen controls, on-demand retransmission, and diagnostics from both devices, use a compatible version of Moonbeam Android.

| Feature | Moonlight | Moonbeam Android |
| --- | :---: | :---: |
| Desktop and game streaming | ✅ | ✅ |
| Host-side virtual HID keyboard and mouse (driver required) | ✅ | ✅ |
| Host-side packet pacing | ✅ | ✅ |
| Lossless local updates on compatible devices | — | ✅ |
| Remote Super Screen controls | — | ✅ |
| On-demand video retransmission | — | ✅ |
| Host and client diagnostics | — | ✅ |
| Mute on disconnect | — | ✅ |
| Phone microphone (VB-CABLE) and automatic keyboard | — | ✅ |

This table describes the features supported by this fork. Older builds may include only some of them. Check the release notes before downloading.

To build the full Windows x64 package, follow the [offline installer instructions](docs/windows_super_screen.md#build-the-offline-installer). Distribute the outer EXE so all bundled drivers can be installed.

## Credits

Thanks to the developers and contributors of [Sunshine](https://github.com/SunshineStream/Sunshine) and [Moonlight](https://moonlight-stream.org/). Sunbeam is maintained and released independently. Please report issues with this fork on the [Sunbeam issue tracker](https://github.com/waw1w1/sunbeam/issues).

| Component | Role in Sunbeam |
| --- | --- |
| [ddns-go](https://github.com/jeessy2/ddns-go) | Thanks to jeessy and the project contributors for dynamic DNS support. Scheduled checks use the official executable. Sunbeam’s [ddns-once](https://github.com/waw1w1/sunbeam/tree/main/tools/ddns-once) helper uses the unmodified upstream Go module for address changes. |
| [Virtual Display Driver 25.7.23](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/tag/25.7.23) | Provides the MttVDD virtual display driver for Super Screen. See the [license](https://github.com/waw1w1/sunbeam/blob/main/cmake/packaging/MttVDD-LICENSE.txt). |
| [Nonary/libvirtualgamepad v0.1.0-beta.10](https://github.com/Nonary/libvirtualgamepad/tree/5a3e4d222dd0b87556d4c564eb58b450ab579fb0) | Connects Sunbeam to virtual HID keyboards and mice on Windows. |
| [Vibeshine 2.18.9](https://github.com/Nonary/vibeshine/releases/tag/2.18.9) | Supplies the signed VHF driver (0.1.0.92) and device setup utility. |

libvirtualgamepad is distributed under the [MIT License](https://github.com/Nonary/libvirtualgamepad/blob/5a3e4d222dd0b87556d4c564eb58b450ab579fb0/LICENSE). Installers that bundle the VHF driver include the full license text and the following copyright notice in `ThirdParty-VHF.txt`.

> Copyright (c) 2026 Chase Payne

ddns-go is distributed under the [MIT License](NOTICE). The Windows package includes the full license and copyright notice in `tools/ddns-go-LICENSE.txt`. You can also read them offline under **About Sunbeam** on the web interface home page.

> Copyright (c) 2020 jeessy

## License

As a derivative of Sunshine, Sunbeam follows the upstream [GNU General Public License version 3 only (GPL-3.0-only)](LICENSE) and retains the upstream copyright notices and [third-party notices](NOTICE). Third-party components and drivers remain the property of their respective copyright holders and are subject to their own license terms.
