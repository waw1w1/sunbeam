/**
 * @file src/platform/windows/audio_restore.h
 * @brief Track Windows playback and recording defaults changed during streaming.
 */
#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace platf {
  class audio_control_t;
  class deinit_t;
}  // namespace platf

namespace platf::audio {
  /**
   * @brief Undo only successful role changes still pointing at the selected endpoint.
   */
  template<size_t Roles>
  struct default_routes_t {
    std::array<std::wstring, Roles> original {};  ///< Original ID for each owned role.
    std::wstring selected;  ///< Endpoint assigned by Sunshine.

    /** @brief Snapshot every role before changing any role and roll back partial failures at teardown. */
    bool assign(const std::wstring &id, auto read, auto write, bool require_all = false) {
      std::array<std::wstring, Roles> before;
      for (size_t role = 0; role < Roles; ++role) {
        before[role] = read(role);
        if (require_all && before[role].empty()) {
          return false;
        }
      }
      selected = id;
      bool success = true;
      for (size_t role = 0; role < Roles; ++role) {
        if (!before[role].empty() && before[role] != id) {
          if (write(role, id)) {
            original[role] = std::move(before[role]);
          } else {
            success = false;
          }
        }
      }
      return success;
    }

    /** @brief Release owned roles, retaining failed restorations for a later retry. */
    bool restore(auto read, auto write) {
      bool complete = true;
      for (size_t role = 0; role < Roles; ++role) {
        if (original[role].empty()) {
          continue;
        }
        auto current = read(role);
        if (current.empty() || (current == selected && !write(role, original[role]))) {
          complete = false;
        } else {
          original[role].clear();
        }
      }
      return complete;
    }
  };

  /** @brief Share one microphone snapshot across overlapping streams, independently of playback. */
  template<size_t Roles>
  class microphone_routes_t {
  public:
    /** @brief Apply the first stream's route only if every original default can be restored. */
    bool connect(const std::wstring &id, auto read, auto write) {
      std::lock_guard lock(mutex);
      if (streams) {
        ++streams;
        return true;
      }
      if (id.empty() || !routes.restore(read, write)) {
        return false;
      }
      if (!routes.assign(id, read, write, true)) {
        routes.restore(read, write);
        return false;
      }
      ++streams;
      return true;
    }

    /** @brief Restore on the last disconnect, retrying transient failures without overwriting manual switches. */
    bool disconnect(auto read, auto write, auto retry) {
      std::lock_guard lock(mutex);
      if (!streams || --streams) {
        return true;
      }
      for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt) {
          retry();
        }
        if (routes.restore(read, write)) {
          return true;
        }
      }
      return false;
    }

  private:
    std::mutex mutex;  ///< Serialize the first connection with the last disconnect.
    size_t streams = 0;  ///< Streams sharing this route.
    default_routes_t<Roles> routes;  ///< Recording defaults owned by Sunbeam.
  };

  /** @brief Keep VB-CABLE selected for the lifetime of the established stream audio worker. */
  std::unique_ptr<platf::deinit_t> route_microphone();

  /** @brief Restore Windows routes and optionally mute the resulting default playback endpoint. */
  bool finish_capture(platf::audio_control_t &control, bool mute);
}  // namespace platf::audio
