/**
 * @file src/platform/windows/ddns.h
 * @brief Windows dynamic DNS integration.
 */
#pragma once

#include <chrono>
#include <nlohmann/json.hpp>

namespace ddns {
  /** @brief Backoff after consecutive failed checks, capped at five minutes. */
  std::chrono::seconds retry_delay(unsigned attempt);
  /** @brief Restore the managed worker when enabled. */
  void start();

  /** @brief Return sanitized configuration, process status or DNS answers, or apply a validated change. */
  nlohmann::json request(const std::string &action, const nlohmann::json &body = nullptr);

  /** @brief Validate settings and merge retained credentials from the same account slot. */
  nlohmann::json normalize(const nlohmann::json &input, const nlohmann::json &previous);

  /** @brief Remove provider credentials before sending configuration to a browser. */
  nlohmann::json redact(nlohmann::json settings);
}  // namespace ddns
