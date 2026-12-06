/**
 * @file src/platform/windows/misc.h
 * @brief Miscellaneous declarations for Windows.
 */
#pragma once

// standard includes
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <ratio>
#include <stop_token>
#include <string>
#include <string_view>

// platform includes
#include <Windows.h>
#include <winnt.h>

namespace platf {
  /**
   * @brief Watch a configuration directory until shutdown, with bounded polling on unsupported volumes.
   * @param directory Directory containing the live policy.
   * @param stop Cancels the wait without waiting for another filesystem event.
   * @param refresh Read and validate the current policy, including on initial registration.
   */
  void watch_config(const std::filesystem::path &directory, std::stop_token stop, const std::function<void()> &refresh);

  /**
   * @brief Write status details to the log.
   *
   * @param prefix Text prefix used when formatting the message.
   * @param status Native status code returned by the platform API.
   */
  void print_status(const std::string_view &prefix, HRESULT status);
  /**
   * @brief Synchronize thread desktop.
   *
   * @return true when the thread desktop was synchronized successfully.
   */
  HDESK syncThreadDesktop();

  /**
   * @brief Build a command that delegates URL activation to the Windows shell.
   *
   * @param command_processor Absolute path to the system command processor.
   * @param url URL to pass unchanged to the shell's default protocol handler.
   * @return Command line suitable for CreateProcessW().
   */
  std::wstring make_url_launch_command(const std::wstring &command_processor, const std::wstring &url);

  /**
   * @brief Read the current Windows high-resolution performance counter.
   *
   * @return Raw QPC tick value from `QueryPerformanceCounter`.
   */
  int64_t qpc_counter();

  /**
   * @brief Map the raw QPC timestamp of a DDX frame onto the steady clock.
   *
   * @param frame_counter Raw QPC ticks reported by Desktop Duplication.
   * @return Frame timestamp on the steady clock.
   */
  std::chrono::steady_clock::time_point ddx_frame_timestamp(int64_t frame_counter);

  /**
   * @brief Map a DDX timestamp using a sampled pair of steady-clock and QPC readings.
   *
   * @param frame_counter Raw QPC ticks reported by Desktop Duplication.
   * @param reference_time Steady-clock time at the reference sample.
   * @param reference_counter Raw QPC ticks at the reference sample.
   * @param frequency QPC ticks per second.
   * @return Frame timestamp on the steady clock, or the reference time for an invalid frequency.
   */
  std::chrono::steady_clock::time_point ddx_frame_timestamp(int64_t frame_counter, std::chrono::steady_clock::time_point reference_time, int64_t reference_counter, int64_t frequency);

  /**
   * @brief Windows Graphics Capture system-relative time expressed in 100 ns units.
   */
  using wgc_system_relative_time_t = std::chrono::duration<int64_t, std::ratio<1, 10'000'000>>;

  /**
   * @brief Map the system-relative timestamp of a WGC frame onto the steady clock.
   *
   * @param frame_time SystemRelativeTime from the captured frame.
   * @return Frame timestamp on the steady clock.
   */
  std::chrono::steady_clock::time_point wgc_frame_timestamp(wgc_system_relative_time_t frame_time);

  /**
   * @brief Map a WGC timestamp using a sampled pair of steady-clock and QPC readings.
   *
   * @param frame_time SystemRelativeTime from the captured frame.
   * @param reference_time Steady-clock time at the reference sample.
   * @param reference_counter Raw QPC ticks at the reference sample.
   * @param frequency QPC ticks per second.
   * @return Frame timestamp on the steady clock, or the reference time for an invalid frequency.
   */
  std::chrono::steady_clock::time_point wgc_frame_timestamp(wgc_system_relative_time_t frame_time, std::chrono::steady_clock::time_point reference_time, int64_t reference_counter, int64_t frequency);

  /**
   * @brief Get file version information from a Windows executable or driver file.
   * @param file_path Path to the file to query.
   * @param version_str Output parameter for version string in format "major.minor.build.revision".
   * @return true if version info was successfully extracted, false otherwise.
   */
  bool getFileVersionInfo(const std::filesystem::path &file_path, std::string &version_str);
}  // namespace platf
