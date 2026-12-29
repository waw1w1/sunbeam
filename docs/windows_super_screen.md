# Windows Super Screen host setup

Windows x64 setup installs one dedicated virtual display adapter on each host. Multiple paired
clients can use that adapter at different times. The Sunbeam Windows service starts the host as LocalSystem in the
interactive desktop session. For a manually started host, run Sunbeam as administrator. Client users do not need
Windows administrator credentials. Ordinary streaming uses the existing display.

## Use Super Screen from Moonbeam

Open **More → Super Screen** on the paired PC in Moonbeam Android. Choose a desktop size and refresh
rate. **Host** uses the configured capture display's pre-switch dimensions, falling back to the primary monitor.
**Client** uses the Android display dimensions. **Custom** takes an explicit width and height, for example
2772 × 1272 at 120 Hz. Moonbeam's video encoding resolution is configured separately.

Enable the option to enter on launch or resume. During a stream, use **Display → Super Screen** in the floating menu to change the mode or
return to the original desktop without closing the application. One stream at a time can own the virtual screen.
Disconnecting releases it. During a stream, Sunbeam can accept a newer display request or a disconnect
while a mode change is in progress. The companion Android client disables the Super Screen button while
waiting for its reply. Use the client's disconnect action to leave during that wait.
A driver call already in progress may still finish before Sunbeam can restore the desktop.
Initial launch and resume still wait for the display setup and encoder probe before starting the stream.

Only an explicit Super Screen enable on launch, resume or during a stream saves a new desktop snapshot.
Live mode changes reuse it until restoration succeeds. Idle recovery, journal archival and ordinary
streaming never capture a new snapshot. Sunbeam checks the monitor's PnP parent because
virtual drivers can report HDMI connectors. Before saving, Sunbeam temporarily detaches identified
virtual outputs. If only virtual outputs are active, it tries to wake a connected physical monitor.
An unknown output or failure to verify a physical desktop blocks the switch. Only the physical layout
is written to disk. On exit it restores available original monitors before disabling its
dedicated adapter, then checks the layout again without applying another change. With no original monitor
available it prefers an existing physical desktop and can bring up an available hardware output first.
A headless host can still release the adapter and retain the journal for an exclusive reconnect.
After successful recovery, Sunbeam tries to restore the pre-stream layout from memory if all its
outputs are still available. A removed virtual device must be recreated by its owner. Crash recovery
uses only the physical journal.

A missing physical monitor or uncertain identity keeps the original journal. Ordinary streaming can
resume on a verified replacement desktop, but Super Screen will not reuse the old layout over that desktop.
Recovery schedules up to six background attempts five seconds apart. After reconnecting the original
monitor, a new Super Screen request or host restart can resume recovery.

If every saved monitor is absent and positively identified as a virtual output from GameViewer or MttVDD,
Sunbeam verifies the replacement physical desktop and adapter cleanup before renaming the journal to
`super_screen.state.virtual-<tick>.bak`. The next switch captures the current desktop. Leave the journal
in place during upgrades. A checksum failure or failed archive operation blocks replacement.

### HDR on the dedicated virtual display

Set HDR in Moonbeam before connecting. Super Screen uses the existing `hdrMode` from `/launch` or `/resume`,
including when the first switch to the virtual screen happens later. Live resolution, orientation and refresh changes
reuse that connection's choice. A new connection reads the setting again. The host never sends an HDR change
to an original monitor. It checks the saved preferences as those monitors return.

Once the requested timing is active, Sunbeam checks the owned CCD adapter, target, monitor interface and active
color mode. If Windows restores its saved extended desktop during the color change, Sunbeam checks ownership
again and reapplies the virtual-only layout once. It waits for the matching DXGI output to report PQ before
encoder probing. Unsupported HDR, policy restrictions, an unsuccessful switch or a missing high-precision
capture path fall back to SDR. A 10-bit SDR stream can still use local updates on eligible 8-bit desktops.
With a compatible Moonbeam renderer using version 4 of the local update protocol,
[local updates](configuration.md#nvenc_local_updates) also work on native HDR10 streams. Older
receivers keep HDR video and optional static frame skipping. Super Screen manages its own topology
independently of ordinary display configuration.

During one probe, Desktop Duplication can reuse the verified virtual output for dummy images.
Each supported encoding mode still creates its own encoder and tests a real keyframe. A stale
DXGI factory, a removed device or a color change requires reopening the output. The live stream
always initializes capture separately. Ordinary displays and Windows Graphics Capture keep their
previous probe behavior.

For the bundled MttVDD 25.7.23 driver, standard HDR uses the built-in EDID and 10-bit HDR mode.
Leave the optional 12-bit `HDRPlus`, `SDR10bit` and custom EDID options alone. The live XML is in the
directory selected by the 64-bit `HKLM\SOFTWARE\MikeTheTech\VirtualDisplayDriver\VDDPATH` value.

To verify a connection, look for `Super Screen HDR: verified` and inspect the latest capture after
`CLIENT CONNECTED`. Expect `DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020`, an FP16 capture surface,
`Color coding: HDR (Rec. 2020 + SMPTE 2084 PQ)`, `Color depth: 10-bit` and a `Super Screen live stream`
entry with HDR metadata. Check the client also switches to HDR and renders highlights correctly.
Encoder-probe messages and bit depth alone do not establish HDR delivery.

To check HDR local drawing, look for `Moonbeam local renderer ready` with `version=4 hdr=true`.
Move the pointer over a quiet desktop. In the same session, check `Moonbeam local updates` for
nonzero `patches` and `applied` counts with `hdr=true`. The static saver’s `local` count only measures
small changes still sent over video.

### Client compatibility

The host advertises `SunshineSuperScreenVersion=1` in the `/serverinfo` XML response when the dedicated adapter
is available. An opted-in client sends `sunshineSuperScreen=1`, `superScreenMode=host|client|custom` and
`superScreenHz` on HTTPS `/launch` and `/resume`. Client and custom modes also send `superScreenWidth` and
`superScreenHeight`. For example, a custom desktop can request `superScreenWidth=2772&superScreenHeight=1272&superScreenHz=120`.
The paired client that owns the active stream can send the same fields to HTTPS `/superscreen`, or send
`sunshineSuperScreen=0` to restore the desktop. Check the XML root's `status_code` and `status_message` before
acknowledging a change. A successful disable can include a message that the physical desktop is usable
while the rest of the original layout awaits recovery. A superseded request or a launch during teardown
can return 409. Clients with the option off omit the extension from launch and resume.

## Read-only viewers

In **Configuration → General → Super Screen connection limit**, set `super_screen_max_clients`
to the total number of connections. The default of 1 reserves the screen for its owner.
Set 2 for one owner and one viewer. Save and apply before connecting. Approve the
**MoonbeamViewer** pairing on the host. The read-only role follows the paired certificate
(CN `Moonbeam Viewer`) even if you give the device a different name.

Both server info endpoints advertise `MoonbeamViewer=2`. Paired viewers use HTTPS
`ViewerWidth` and `ViewerHeight` to resume the active screen with `viewer=1`, 30 FPS
and 15000 Kbps. Viewers cannot control the host, supply microphone audio, switch screens
or start or cancel apps. Disconnect viewers before changing the display. Ending the
owner stream stops viewers before the physical desktop returns.

## Install, repair or remove the host

On Windows x64, use the full Sunbeam setup executable. Run it from the interactive desktop and allow the Windows
elevation prompt. The installer includes the signed driver, creates one dedicated adapter, and leaves it disabled
until a client requests Super Screen. On a fresh host, Windows may ask whether to install the signed device
software. Select **Install** for this operation and leave any option to always trust the publisher cleared.
Cancelling that prompt cancels setup. Managed hosts retain their existing Windows driver-signing policy.

Sunbeam bundles the four driver files from the VirtualDrivers 25.7.23 release. The upstream archive
`VirtualDisplayDriver-x86.Driver.Only.zip` targets AMD64 and has SHA-256
`E24210692B442B39AF763536330CE78B423F19342B7A7792C26DE3944E418B3A`. The installer checks each file's
SHA-256 and the catalog signature before registration.
[Upstream release and hashes](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/expanded_assets/25.7.23)

The private XML and device receipt live in **Program Files → Sunshine Super Screen**. Repair and upgrade
reuse a matching adapter and preserve its settings. If the host already uses MttVDD for another application,
setup reports a conflict because the driver has one machine-wide configuration directory. The installer leaves
that adapter and its settings in place. End active streams before changing the Windows installation.

To remove the driver, uninstall Sunbeam from Windows Installed apps. The installer identifies the dedicated
device by its recorded instance ID. It retains preexisting or shared driver-store packages and unrelated files.

## Build the offline installer

Start from a recursive checkout in an MSYS2 UCRT64 shell on Windows x64. Follow the
[Windows build instructions](building.md#windows) for static Qt, native Node.js and the .NET SDK.
Put Go (the version required by [go.mod](https://github.com/waw1w1/sunbeam/blob/main/tools/ddns-once/go.mod) or newer) on the build PATH.
The UCRT64 libarchive package provides `bsdtar` for extracting the VHF driver. Use the release's
numeric version when setting `BUILD_VERSION`.

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-libarchive
export BRANCH=main BUILD_VERSION=0.0.24
cmake -S . -B cmake-build-release -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTS=OFF -DBUILD_DOCS=OFF -DSUNSHINE_PACKAGE_SUPER_SCREEN=ON \
  -DSUNBEAM_PACKAGE_VHF=ON -DSUNBEAM_PACKAGE_VBCABLE=ON
cmake --build cmake-build-release --target super-screen-installer
```

Distribute `cmake-build-release/cpack_artifacts/Sunbeam-Windows-AMD64-SuperScreen-Setup.exe`.
The outer EXE runs the driver installers. It contains the MSI, both DDNS programs, the virtual display,
HID and microphone drivers, and their notices. End users need no build tools or extra downloads.

CMake downloads the pinned driver archives at build time and checks their SHA-256 hashes. To reuse
existing downloads, set `MTT_DRIVER_ARCHIVE`, `SUNBEAM_VHF_ARCHIVE` and `SUNBEAM_VBCABLE_ARCHIVE` to the
original release files. For VHF, CMake extracts four files from
[Vibeshine 2.18.9](https://github.com/Nonary/vibeshine/releases/tag/2.18.9) without running the installer.
An explicit `SUNSHINE_VHF_PAYLOAD_DIR` also enables VHF and skips the archive and extractor. Supply
`VibeshineVhfGamepadDeviceSetup.exe` and `VibeshineVhfGamepad` with the `.inf`, `.cat` and `.dll` extensions.
Both paths check the same four hashes. Uninstall keeps the shared driver. The MSI includes the Nonary
client license and seeds `config/stream.live` only when absent.

MinGW GCC can use a compatible `ld.lld` to reduce the size of standalone x64 Release tools. The
normal linker works without it. Set `SUNSHINE_TOOLS_LLD=OFF` to force the normal linker.

### Optional phone microphone for Windows x64

The full x64 EXE includes the original [VB-CABLE Pack 46](https://vb-audio.com/Cable/) by default.
For offline builds set `SUNBEAM_VBCABLE_ARCHIVE` to the standard ZIP. CMake checks its SHA-256.
Set `SUNBEAM_PACKAGE_VBCABLE=OFF` to omit the driver. Keep the [donationware notice](https://github.com/waw1w1/sunbeam/blob/main/cmake/packaging/VB-CABLE.txt)
and follow the [distribution terms](https://vb-audio.com/Services/licensing.htm). Paid variants are excluded.

The outer bundle checks the standard VBAudioVACMME service registration. It skips an existing
installation and runs the original x64 setup on a fresh machine. Restart Windows after driver setup.
The MSI includes the original ZIP and license under `drivers/VB-CABLE` for manual repair.
Uninstalling Sunbeam leaves the shared driver in place.

Select the **system default** microphone in the receiving app. Keep normal speakers or headphones
as the Windows playback default. If both cable endpoints are active and external audio management is off, the host temporarily selects **CABLE Output** for recording and communications. It writes phone audio only to **CABLE Input**. The final stream disconnect restores the original recording defaults unless the user changed them.

Native Windows Release builds precompile the D3D11 shaders. Changes to installed HLSL files or their
includes trigger compilation from source. The compact Windows x64 FFmpeg registry uses the matching
build-deps source and bundled config. Set `SUNSHINE_COMPACT_FFMPEG=OFF` to use the full registry
with a custom dependency build.

## Joint testing on an occupied desktop

For a local Windows test build, configure with `-DSUNSHINE_JOINT_TEST_PRESERVE_DISPLAYS=ON`.
This option is off in daily builds. The test host requires the driver to expose a separate extended
output to the right of the original desktop. It checks the saved monitor identities, positions,
orientations and timings before selecting an already advertised mode on the virtual source.
When Windows publishes the target before the active extension, the host waits briefly while the
original desktop remains verifiable. On disconnect it releases the dedicated adapter and verifies
the original layout. An unavailable extension or timing produces a client-visible error.

The installed mode list is read from the 64-bit `VDDPATH` under
`HKLM\SOFTWARE\MikeTheTech\VirtualDisplayDriver`. The XML shipped alongside the installer is
only the driver payload; check the runtime directory when choosing a test mode.
