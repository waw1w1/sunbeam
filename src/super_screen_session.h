/**
 * @file src/super_screen_session.h
 * @brief Parse super screen requests and bind display ownership to a stream generation.
 */
#pragma once

// standard includes
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

// local includes
#include "super_screen.h"

namespace super_screen {
  /** @brief Result encoded in GameStream's XML status attributes. */
  struct result_t {
    int code = 200;  ///< GameStream status code.
    const char *message = "";  ///< Error message suitable for display to the client.
  };

  /**
   * @brief Decode an optional display request, rejecting duplicate and malformed parameters.
   *
   * @param args Parsed GameStream query parameters.
   * @param required Whether an explicit enable or disable value is mandatory.
   * @param request Receives the selected virtual mode, or no value for physical capture.
   * @return Success or a parameter validation error.
   */
  template<class Args>
  result_t parse(const Args &args, bool required, std::optional<request_t> &request) {
    request.reset();
    auto value = [&](const char *key) -> std::string_view {
      const auto [first, last] = args.equal_range(key);
      return first != last && std::next(first) == last ? std::string_view(first->second) : std::string_view();
    };
    if (!required && !args.count("sunshineSuperScreen")) {
      return {};
    }
    if (value("sunshineSuperScreen") == "0") {
      return {};
    }
    if (value("sunshineSuperScreen") != "1") {
      return {400, "Expected sunshineSuperScreen=0 or 1"};
    }
    auto number = [&](const char *key, int maximum) {
      const auto text = value(key);
      if (text.empty()) {
        return 0;
      }
      int parsed = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
      return error == std::errc() && end == text.data() + text.size() && parsed > 0 && parsed <= maximum ? parsed : 0;
    };
    request_t settings {};
    const auto mode = value("superScreenMode");
    if (mode == "host") {
      settings.mode = mode_t::host;
    } else if (mode == "client" || mode == "custom") {
      settings.mode = mode == "client" ? mode_t::client : mode_t::custom;
      settings.width = number("superScreenWidth", 16384);
      settings.height = number("superScreenHeight", 16384);
      if (!settings.width || !settings.height) {
        return {400, "Expected super screen dimensions between 1 and 16384 pixels"};
      }
    } else {
      return {400, "Unknown super screen mode"};
    }
    settings.hz = number("superScreenHz", 1000);
    if (!settings.hz) {
      return {400, "Expected a super screen refresh rate between 1 and 1000 Hz"};
    }
    request = settings;
    return {};
  }

  /** @brief Bind serialized display operations to authenticated stream generations. */
  class sessions_t {
    /** @brief One admitted display intent and its cancellation signal. */
    struct transition_t {
      std::optional<request_t> request;  ///< New settings or an explicit disable.
      std::stop_source stop {};  ///< Canceled by disconnect or a newer intent.
    };

  public:
    /** @brief A runtime change admitted against a specific connected generation. */
    struct update_ticket_t {
    private:
      friend class sessions_t;
      std::uint32_t id = 0;  ///< RTSP stream identifier.
      std::weak_ptr<transition_t> transition;  ///< Identity of the admitted intent.
    };

    /**
     * @brief Bind this registry to a display backend.
     *
     * @param available Checks driver availability.
     * @param apply Activates a requested mode with cancellation support.
     * @param restore Restores the original desktop.
     * @param initial_recovery Recovery stage inherited at startup.
     */
    sessions_t(
      bool (*available)(),
      bool (*apply)(const request_t &, std::stop_token),
      restore_result_t (*restore)(),
      restore_result_t initial_recovery = restore_result_t::complete
    ):
        recovery_(initial_recovery),
        available_(available),
        apply_(apply),
        restore_(restore) {}

    /**
     * @brief Reserve an RTSP launch slot before display probing or app startup.
     *
     * @param id RTSP launch identifier.
     * @param cert Authenticated client certificate.
     * @param request Virtual mode, or no value for physical capture.
     * @param hdr Client HDR preference retained across runtime mode changes.
     * @return Launch admission and display preparation status.
     */
    result_t begin(std::uint32_t id, const std::string &cert, const std::optional<request_t> &request, bool hdr = false) {
      if (cert.empty()) {
        return {403, "A paired client certificate is required"};
      }
      auto entry = std::make_shared<entry_t>(cert, hdr);
      std::shared_ptr<transition_t> transition;
      {
        std::lock_guard lock(mutex_);
        if (restoring_ || (request && !entries_.empty()) || std::any_of(entries_.begin(), entries_.end(), [](const auto &item) {
              const auto &active = *item.second;
              return active.phase != connected || active.owns_display || active.transition;
            })) {
          return {409, "The requested display or RTSP launch slot is in use"};
        }
        if (!physical_ready(recovery_) && !entries_.empty()) {
          return {503, "Previous super screen display restoration is pending"};
        }
        if (!request && physical_ready(recovery_)) {
          entry->phase = pending;
        } else {
          entry->transition = transition = std::make_shared<transition_t>(transition_t {request});
        }
        if (!entries_.try_emplace(id, entry).second) {
          return {409, "Stream generation is in use"};
        }
        if (entry->phase == pending) {
          return {};
        }
      }

      std::lock_guard device_lock(device_mutex_);
      auto result = change(*entry, transition, admitting);
      bool rollback = false;
      {
        std::lock_guard lock(mutex_);
        if (entry->phase != admitting) {
          rollback = result.code == 200 && entry->owns_display;
          result = expired();
        }
        entry->transition.reset();
        if (result.code == 200) {
          entry->phase = pending;
          return result;
        }
        // A failed or canceled launch retains its slot until its device work has ended.
        entry->phase = stopping;
      }
      if (rollback) {
        restore_display(entry.get());
      }
      {
        std::lock_guard lock(mutex_);
        entries_.erase(id);
      }
      return result;
    }

    /**
     * @brief Reserve a read-only slot and pin the owner's desktop until departure.
     * @param id New launch generation.
     * @param cert Authenticated viewer certificate.
     * @param limit Total participants including the owner.
     * @return Admission result before checking the pinned desktop size.
     */
    result_t begin_viewer(std::uint32_t id, const std::string &cert, std::size_t limit) {
      std::lock_guard lock(mutex_);
      if (cert.empty()) {
        return {403, "A paired viewer is required"};
      }
      if (!has_owner_locked() || std::ranges::any_of(entries_, [&](const auto &item) {
            return item.second->phase != connected || item.second->cert == cert;
          })) {
        return {409, "A stable Super Screen and a new viewer are required"};
      }
      if (entries_.size() >= limit) {
        return {409, "Super Screen connection limit reached"};
      }
      auto entry = std::make_shared<entry_t>(cert, false);
      entry->viewer = true;
      entry->phase = pending;
      if (!entries_.try_emplace(id, entry).second) {
        return {409, "Stream generation is in use"};
      }
      return {};
    }

    /** @brief Check for an active virtual display with a connected owner. */
    bool has_owner() {
      std::lock_guard lock(mutex_);
      return has_owner_locked();
    }

    /**
     * @brief Admit a single ANNOUNCE for the current pending stream.
     *
     * @param id RTSP launch identifier.
     * @return True if this call claimed the pending launch.
     */
    bool claim(std::uint32_t id) {
      std::lock_guard lock(mutex_);
      auto it = entries_.find(id);
      if (it == entries_.end() || it->second->phase != pending) {
        return false;
      }
      it->second->phase = starting;
      return true;
    }

    /**
     * @brief Mark the matching stream's control connection established.
     *
     * @param id RTSP launch identifier.
     */
    void connect(std::uint32_t id) {
      std::lock_guard lock(mutex_);
      auto it = entries_.find(id);
      if (it != entries_.end() && it->second->phase == starting) {
        it->second->phase = connected;
      }
    }

    /**
     * @brief Reject runtime changes once stream shutdown has begun.
     *
     * @param id RTSP launch identifier.
     */
    void disconnect(std::uint32_t id) {
      std::shared_ptr<transition_t> transition;
      {
        std::lock_guard lock(mutex_);
        auto it = entries_.find(id);
        if (it == entries_.end()) {
          return;
        }
        it->second->phase = stopping;
        transition = std::move(it->second->transition);
      }
      if (transition) {
        transition->stop.request_stop();
      }
    }

    /**
     * @brief Prevent an unclaimed launch from accepting ANNOUNCE before slow teardown starts.
     *
     * @param id RTSP launch identifier.
     * @return True if the pending launch was marked as stopping.
     */
    bool retire_pending(std::uint32_t id) {
      std::lock_guard lock(mutex_);
      const auto it = entries_.find(id);
      if (it == entries_.end() || it->second->phase != pending) {
        return false;
      }
      it->second->phase = stopping;
      return true;
    }

    /**
     * @brief Authenticate a runtime operation before it is queued for device execution.
     * @param cert Paired client certificate.
     * @param request Desired settings or an explicit disable.
     * @param ticket Receives the admitted operation on success.
     * @return GameStream status for the admission step.
     */
    result_t prepare_update(std::string_view cert, const std::optional<request_t> &request, update_ticket_t &ticket) {
      std::shared_ptr<transition_t> previous;
      {
        std::lock_guard lock(mutex_);
        if (entries_.size() != 1 || entries_.begin()->second->viewer) {
          return {409, "A single active stream is required"};
        }
        auto &[id, entry] = *entries_.begin();
        if (entry->phase != connected || cert.empty() || cert != entry->cert) {
          return {403, "The current stream belongs to a different connection or is still starting"};
        }
        auto transition = std::make_shared<transition_t>(transition_t {request});
        ticket.id = id;
        ticket.transition = transition;
        previous = std::exchange(entry->transition, std::move(transition));
      }
      if (previous) {
        previous->stop.request_stop();
      }
      return {};
    }

    /**
     * @brief Abandon an admitted operation when it cannot be queued or executed.
     *
     * @param ticket Previously admitted display operation.
     */
    void cancel_update(const update_ticket_t &ticket) {
      const auto transition = ticket.transition.lock();
      if (!transition) {
        return;
      }
      {
        std::lock_guard lock(mutex_);
        const auto it = entries_.find(ticket.id);
        if (it == entries_.end() || it->second->transition != transition) {
          return;
        }
        it->second->transition.reset();
      }
      transition->stop.request_stop();
    }

    /**
     * @brief Execute an admitted change if its stream and intent are still current.
     *
     * @param ticket Previously admitted display operation.
     * @return Display change result or the reason the ticket was rejected.
     */
    result_t execute_update(const update_ticket_t &ticket) {
      const auto transition = ticket.transition.lock();
      if (!transition) {
        return expired();
      }
      std::lock_guard device_lock(device_mutex_);
      std::shared_ptr<entry_t> entry;
      {
        std::lock_guard lock(mutex_);
        const auto it = entries_.find(ticket.id);
        if (it == entries_.end() || !current(*it->second, transition, connected)) {
          return expired();
        }
        entry = it->second;
      }
      auto result = change(*entry, transition, connected);
      {
        std::lock_guard lock(mutex_);
        if (!current(*entry, transition, connected)) {
          return expired();
        }
        entry->transition.reset();
      }
      return result;
    }

    /**
     * @brief Apply a runtime change synchronously after authenticating the sole active stream.
     *
     * @param cert Certificate presented by the caller.
     * @param request Desired mode, or no value to leave Super Screen.
     * @return Admission or display change result.
     */
    result_t update(std::string_view cert, const std::optional<request_t> &request) {
      update_ticket_t ticket;
      const auto result = prepare_update(cert, request, ticket);
      return result.code == 200 ? execute_update(ticket) : result;
    }

    /**
     * @brief Release a stream and report whether physical capture is safe.
     *
     * @param id RTSP launch identifier.
     * @param only_pending Leave an already claimed stream untouched.
     * @return True if no teardown was needed or physical capture is ready.
     */
    bool end(std::uint32_t id, bool only_pending = false) {
      std::shared_ptr<entry_t> entry;
      std::shared_ptr<transition_t> transition;
      {
        std::lock_guard lock(mutex_);
        const auto it = entries_.find(id);
        if (it == entries_.end() || (only_pending && it->second->phase != pending)) {
          return true;
        }
        entry = it->second;
        entry->phase = stopping;
        transition = std::move(entry->transition);
      }
      if (transition) {
        transition->stop.request_stop();
      }
      std::lock_guard device_lock(device_mutex_);
      bool owns_display;
      {
        std::lock_guard lock(mutex_);
        const auto it = entries_.find(id);
        if (it == entries_.end() || it->second != entry) {
          return physical_ready(recovery_);
        }
        owns_display = entry->owns_display;
      }
      if (owns_display) {
        restore_display(entry.get());
      }
      std::lock_guard lock(mutex_);
      entries_.erase(id);
      return physical_ready(recovery_);
    }

    /**
     * @brief Retry pending layout recovery with no stream or with its sole original owner.
     *
     * @param retry Callback that attempts to restore the saved desktop.
     * @return True when this attempt completes recovery.
     */
    bool try_background_restore(restore_result_t (*retry)()) {
      std::unique_lock device_lock(device_mutex_, std::try_to_lock);
      if (!device_lock) {
        return false;
      }
      std::shared_ptr<entry_t> owner;
      {
        std::lock_guard lock(mutex_);
        if (entries_.size() == 1) {
          owner = entries_.begin()->second;
          if (owner->phase != connected || !owner->may_retry_layout || owner->transition) {
            return false;
          }
        } else if (!entries_.empty()) {
          return false;
        }
        restoring_ = true;
      }
      const auto restored = invoke_restore(retry);
      std::lock_guard lock(mutex_);
      record_restoration(owner.get(), restored);
      restoring_ = false;
      return restored == restore_result_t::complete;
    }

  private:
    /** @brief Stream lifecycle stages used to arbitrate display changes. */
    enum phase_e {
      admitting,  ///< Reserved while the desktop is being prepared.
      pending,  ///< Ready for RTSP ANNOUNCE.
      starting,  ///< RTSP accepted ANNOUNCE.
      connected,  ///< Control channel established.
      stopping  ///< Disconnect in progress.
    };

    /** @brief Authenticated stream generation and its display lease. */
    struct entry_t {
      /** @brief Reserve a stream with the paired request identity. */
      entry_t(const std::string &cert, bool hdr):
          cert(cert),
          hdr(hdr) {}

      std::string cert;  ///< Authenticated HTTPS peer certificate.
      const bool hdr;  ///< Per-connection HDR choice retained even when Super Screen starts later.
      phase_e phase = admitting;  ///< RTSP/control handshake progress.
      bool viewer = false;  ///< Never inherit display ownership.
      bool owns_display = false;  ///< This stream owns the display snapshot or awaits physical restoration.
      bool may_retry_layout = false;  ///< The stream reached physical capture and may retry its pending original layout.
      std::optional<request_t> applied;  ///< Last verified mode, if it is still known to be active.
      std::shared_ptr<transition_t> transition;  ///< Most recently admitted change.
    };

    /** @brief Find a verified active owner under the registry lock. */
    bool has_owner_locked() const {
      return std::ranges::any_of(entries_, [](const auto &item) {
        const auto &entry = *item.second;
        return entry.phase == connected && entry.applied && !entry.transition;
      });
    }

    /** @brief Status for work invalidated by a newer intent or stream shutdown. */
    static result_t expired() {
      return {409, "The super screen request no longer belongs to the current stream state"};
    }

    /** @brief Check lifecycle and intent identity while holding the state lock. */
    static bool current(const entry_t &entry, const std::shared_ptr<transition_t> &transition, phase_e phase) {
      return entry.phase == phase && entry.transition == transition;
    }

    /** @brief Compare effective settings, excluding unused dimensions in host mode. */
    static bool same_mode(const request_t &lhs, const request_t &rhs) {
      return lhs.mode == rhs.mode && lhs.hz == rhs.hz &&
             (lhs.mode == mode_t::host || (lhs.width == rhs.width && lhs.height == rhs.height));
    }

    /** @brief Treat unexpected backend restoration failures as retryable. */
    static restore_result_t invoke_restore(restore_result_t (*restore)()) {
      try {
        return restore();
      } catch (...) {
        return restore_result_t::failed;
      }
    }

    /** @brief Whether ordinary capture can use a verified physical desktop. */
    static bool physical_ready(restore_result_t result) {
      return result == restore_result_t::complete || result == restore_result_t::physical_only || result == restore_result_t::replacement_desktop;
    }

    /** @brief Update recovery and lease state while holding the state lock. */
    void record_restoration(entry_t *entry, restore_result_t restored) {
      recovery_ = restored;
      if (entry) {
        entry->applied.reset();
        entry->owns_display = !physical_ready(restored);
        if (physical_ready(restored)) {
          entry->may_retry_layout = restored != restore_result_t::complete;
        }
      }
    }

    /** @brief Restore the physical desktop while holding the device lock, and record the verified outcome. */
    restore_result_t restore_display(entry_t *entry) {
      const auto restored = invoke_restore(restore_);
      std::lock_guard lock(mutex_);
      record_restoration(entry, restored);
      return restored;
    }

    /** @brief Execute device work for the specified intent without holding the state lock. */
    result_t change(entry_t &entry, const std::shared_ptr<transition_t> &transition, phase_e phase) {
      const auto &request = transition->request;
      restore_result_t recovery;
      entry_t *recovery_owner;
      {
        std::lock_guard lock(mutex_);
        if (!current(entry, transition, phase)) {
          return expired();
        }
        recovery = recovery_;
        recovery_owner = entry.owns_display || entry.may_retry_layout ? &entry : nullptr;
      }
      if (!request) {
        if (recovery_owner || !physical_ready(recovery)) {
          recovery = restore_display(recovery_owner);
        }
        std::lock_guard lock(mutex_);
        if (!current(entry, transition, phase)) {
          return expired();
        }
        if (!physical_ready(recovery)) {
          return {503, "Super screen display restoration is pending"};
        }
        if (phase == connected && recovery != restore_result_t::complete) {
          return {200, "Physical display restored. Original layout recovery is pending"};
        }
        return {};
      }
      if (recovery != restore_result_t::complete) {
        recovery = restore_display(recovery_owner);
        if (recovery != restore_result_t::complete && recovery != restore_result_t::originals_missing && recovery != restore_result_t::replacement_desktop) {
          return {503, "Previous super screen display restoration is pending"};
        }
      }
      {
        std::lock_guard lock(mutex_);
        if (!current(entry, transition, phase)) {
          return expired();
        }
        if (entry.applied && same_mode(*entry.applied, *request)) {
          return {};
        }
      }
      try {
        if (!available_()) {
          return {503, "Super screen driver unavailable"};
        }
      } catch (...) {
        return {503, "Super screen driver unavailable"};
      }
      bool owns_display;
      {
        std::lock_guard lock(mutex_);
        if (!current(entry, transition, phase)) {
          return expired();
        }
        owns_display = entry.owns_display;
        entry.applied.reset();
        // Reserve restoration ownership before any hardware mutation can happen.
        entry.owns_display = true;
      }

      bool applied = false;
      bool threw = false;
      try {
        auto settings = *request;
        settings.hdr = entry.hdr;
        applied = apply_(settings, transition->stop.get_token());
      } catch (...) {
        threw = true;
      }
      bool still_current;
      {
        std::lock_guard lock(mutex_);
        still_current = current(entry, transition, phase);
        if (still_current && applied) {
          entry.may_retry_layout = false;
          recovery_ = restore_result_t::complete;
          entry.applied = request;
          return {};
        }
      }
      // A failed live edit can retain its preceding lease. First, canceled, and
      // exceptional applications may leave the backend in a partially applied state.
      if (!owns_display || !still_current || threw || recovery == restore_result_t::originals_missing) {
        restore_display(&entry);
      }
      return still_current ? result_t {503, "Failed to apply the requested super screen mode"} : expired();
    }

    std::mutex mutex_;  ///< Protects stream and recovery state without waiting for backend operations.
    std::mutex device_mutex_;  ///< Serializes backend operations across all generations.
    std::map<std::uint32_t, std::shared_ptr<entry_t>> entries_;  ///< Admitted or streaming generations.
    restore_result_t recovery_;  ///< Last physical desktop recovery outcome.
    bool restoring_ = false;  ///< Background layout recovery is running and blocks launch admission.
    bool (*available_)();  ///< Platform capability detector.
    bool (*apply_)(const request_t &, std::stop_token);  ///< Cancellable mode change operation.
    restore_result_t (*restore_)();  ///< Snapshot restoration operation.
  };

  /**
   * @brief Return the shared GameStream display ownership registry.
   *
   * @return The process-wide display session registry.
   */
  inline sessions_t &sessions() {
    static sessions_t registry(backend::available, backend::apply, backend::restore_state, restore_result_t::failed);
    return registry;
  }
}  // namespace super_screen
