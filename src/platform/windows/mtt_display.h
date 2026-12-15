/**
 * @file src/platform/windows/mtt_display.h
 * @brief Manage the dedicated MttVDD Super Screen adapter.
 */
#pragma once

// standard includes
#include <iosfwd>
#include <optional>
#include <stop_token>
#include <string>

// platform includes
#include <windows.h>

namespace platf::super_screen {
  /**
   * @brief Controls the single MttVDD instance provisioned for Sunshine.
   */
  class mtt_display_t {
  public:
    /**
     * @brief Check for a supported device and Sunshine-owned settings.
     *
     * @return True when a compatible dedicated display can be configured.
     */
    static bool available();

    /**
     * @brief Re-identify the connected, owned adapter after a device rebuild without changing any settings.
     *
     * @param adapter Receives the adapter LUID of the dedicated display.
     * @param target Receives its target ID on that adapter.
     * @return True if the owned virtual target was located.
     */
    static bool current_target(LUID &adapter, UINT32 &target);

    /**
     * @brief Publish a mode and wait for the dedicated Windows display target.
     * @param width Requested horizontal pixels.
     * @param height Requested vertical pixels.
     * @param hz Requested refresh rate in Hertz.
     * @param adapter Receives the CCD target adapter LUID.
     * @param target Receives the CCD target identifier.
     * @param error Receives a diagnostic on failure.
     * @param stop Cancellation from the owning session.
     * @return True when the target is available for configuration.
     */
    bool prepare(unsigned width, unsigned height, unsigned hz, LUID &adapter, UINT32 &target, std::string &error, std::stop_token stop = {});

    /**
     * @brief Persistently disable the dedicated adapter if it is still installed.
     * @param error Receives a diagnostic on failure.
     * @return True if the adapter is disabled or conclusively absent.
     */
    bool release(std::string &error);
  };

  namespace detail {
    /**
     * @brief Finish adapter teardown with replaceable device operations.
     * @param find_owned_adapter Looks up a present, owned adapter and throws for ambiguous, unowned, or unreadable matches.
     * @param disable_adapter Disables the validated device and throws on failure.
     * @param confirm_absence Checks the full device list when the normal lookup finds no adapter and throws unless absence is verified.
     * @param error Receives a diagnostic on failure.
     * @return True if the dedicated adapter is confirmed absent or has been disabled.
     */
    bool release_mtt_adapter(std::optional<DWORD> (*find_owned_adapter)(), void (*disable_adapter)(DWORD), void (*confirm_absence)(), std::string &error);

    /**
     * @brief Write updated driver XML if the requested mode is missing.
     * @param input Existing MttVDD UTF-8 XML.
     * @param output Receives the replacement document when an update is needed.
     * @param width Requested horizontal pixels.
     * @param height Requested vertical pixels.
     * @param hz Requested refresh rate.
     * @param allow_new_mode Allow adding a driver mode when the installed list does not contain it.
     * @return True if output contains a replacement document.
     * @throws std::exception If the configuration cannot safely be updated.
     */
    bool update_mtt_mode(std::istream &input, std::ostream &output, unsigned width, unsigned height, unsigned hz, bool allow_new_mode = true);
  }  // namespace detail
}  // namespace platf::super_screen
