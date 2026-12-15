/**
 * @file src/platform/windows/ddns.h
 * @brief Windows dynamic DNS integration.
 */
#pragma once

#include <chrono>
#include <nlohmann/json.hpp>

namespace ddns {
  /**
   * @brief Backoff after consecutive failed checks, capped at five minutes.
   *
   * @param attempt Retry index for the current sequence of failures.
   * @return Delay before the next check.
   */
  std::chrono::seconds retry_delay(unsigned attempt);
  /** @brief Restore the managed worker when enabled. */
  void start();

  /**
   * @brief Return sanitized configuration, process status or DNS answers, or apply a validated change.
   *
   * @param action Management operation to perform.
   * @param body Optional settings or lookup parameters.
   * @return Browser-safe result for the selected operation.
   */
  nlohmann::json request(const std::string &action, const nlohmann::json &body = nullptr);

  /**
   * @brief Validate settings and merge retained credentials from the same account slot.
   *
   * @param input Proposed settings.
   * @param previous Stored settings used for unchanged account fields.
   * @return Validated configuration suitable for persistence.
   */
  nlohmann::json normalize(const nlohmann::json &input, const nlohmann::json &previous);

  /**
   * @brief Remove provider credentials before sending configuration to a browser.
   *
   * @param settings Copy of the stored configuration.
   * @return Settings with provider secrets removed.
   */
  nlohmann::json redact(nlohmann::json settings);
}  // namespace ddns
