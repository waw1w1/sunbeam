# Windows Super Screen host setup

Windows x64 setup installs one dedicated virtual display adapter on each host. Multiple paired
clients can use that adapter at different times. The Sunshine Windows service starts the host as LocalSystem in the
interactive desktop session. For a manually started host, run Sunshine as administrator. Client users do not need
Windows administrator credentials. Ordinary streaming uses the existing display.

## Use the screen from Moonlight

In the companion Android client, long-press the paired PC and open **Super Screen**. Choose a desktop size and refresh
rate. **Host** uses the configured capture display's pre-switch dimensions, falling back to the primary monitor.
**Client** uses the Android display dimensions. **Custom** takes an explicit width and height, for example
2772 × 1272 at 120 Hz. Moonlight's video encoding resolution is configured separately.

Enable the option to enter on launch or resume. The **Super Screen** button inside a stream changes the mode or
returns to the original desktop without closing the application. One stream at a time can own the virtual screen.
Disconnecting releases it. During a stream, Sunshine can accept a newer display request or a disconnect
while a mode change is in progress. The companion Android client disables the Super Screen button while
waiting for its reply. Use the client's disconnect action to leave during that wait.
A driver call already in progress may still finish before Sunshine can restore the desktop.
Initial launch and resume still wait for the display setup and encoder probe before starting the stream.

If an original monitor is unplugged, Sunshine first restores a usable desktop on the original monitors
Windows can identify. It retains the saved layout for the others. Ordinary streaming can resume after
a physical desktop is verified. After reconnecting the missing monitor, allow time for Windows to detect it
and for the next five-second recovery attempt. Recovery waits for a different active stream to release
the desktop before changing its layout. If every original monitor has disappeared, Sunshine releases its dedicated adapter,
checks the desktop Windows selected and tries an available physical output if needed. Even on a headless
host it retains the layout journal and can create a new virtual display on the next exclusive connection.
Ordinary streaming resumes once a usable physical desktop has been verified.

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

## Install, repair or remove the host

On Windows x64, use the Sunshine setup executable. Run it from the interactive desktop and allow the Windows
elevation prompt. The installer includes the signed driver, creates one dedicated adapter, and leaves it disabled
until a client requests Super Screen. On a fresh host, Windows may ask whether to install the signed device
software. Select **Install** for this operation and leave any option to always trust the publisher cleared.
Cancelling that prompt cancels setup. Managed hosts retain their existing Windows driver-signing policy.

Sunshine bundles the four driver files from the VirtualDrivers 25.7.23 release. The upstream archive
`VirtualDisplayDriver-x86.Driver.Only.zip` targets AMD64 and has SHA-256
`E24210692B442B39AF763536330CE78B423F19342B7A7792C26DE3944E418B3A`. The installer checks each file's
SHA-256 and the catalog signature before registration.
[Upstream release and hashes](https://github.com/VirtualDrivers/Virtual-Display-Driver/releases/expanded_assets/25.7.23)

The private XML and device receipt live in **Program Files → Sunshine Super Screen**. Repair and upgrade
reuse a matching adapter and preserve its settings. If the host already uses MttVDD for another application,
setup reports a conflict because the driver has one machine-wide configuration directory. The installer leaves
that adapter and its settings in place. End active streams before changing the Windows installation.

To remove the driver, uninstall Sunshine from Windows Installed apps. The installer identifies the dedicated
device by its recorded instance ID. It retains preexisting or shared driver-store packages and unrelated files.

## Build the offline installer

For an x64 Windows developer build, configure CMake with `-DSUNSHINE_PACKAGE_SUPER_SCREEN=ON` and build the
`super-screen-installer` target. Packaging uses WiX 4 and the pinned upstream driver archive. To build from
a local copy of the archive, set `MTT_DRIVER_ARCHIVE` to its path. Distribute the resulting
`Sunshine-Windows-AMD64-SuperScreen-Setup.exe` from the CPack output directory. This EXE contains both
the host installer and the signed driver payload.

For the Recovery and VHF edition, also set `SUNSHINE_VHF_PAYLOAD_DIR` to a local directory containing
the original Vibeshine 2.18.9 files `VibeshineVhfGamepadDeviceSetup.exe` and `VibeshineVhfGamepad`
with the `.inf`, `.cat` and `.dll` extensions. CMake checks all four hashes. The bundle installs the
shared keyboard and mouse driver and keeps it on uninstall. The MSI includes the Nonary client license
and seeds `config/stream.live` only when absent. Keep using the outer EXE for driver installation.

### Optional phone microphone for Windows x64

The full x64 EXE includes the original [VB-CABLE Pack 46](https://vb-audio.com/Cable/) by default.
For offline builds set `SUNBEAM_VBCABLE_ARCHIVE` to the standard ZIP. CMake checks its SHA-256.
Set `SUNBEAM_PACKAGE_VBCABLE=OFF` to omit the driver. Keep the [donationware notice](../cmake/packaging/VB-CABLE.txt)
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
