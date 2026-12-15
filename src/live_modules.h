/**
 * @file src/live_modules.h
 * @brief Bounded arithmetic modules for live stream policy and diagnostics.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace stream::live {
  /** @brief A loop-free postfix expression compiled on the loader thread. */
  class expression_t {
    /** @brief One verified arithmetic instruction. */
    struct instruction_t {
      int op;  ///< Negative for an input, zero for a literal, positive for an operator.
      double literal;  ///< Constant operand.
    };

    std::vector<instruction_t> code;  ///< Verified instructions in evaluation order.

  public:
    /**
     * @brief Compile a formula against an explicit ordered set of input names.
     *
     * @param line Stream containing the expression.
     * @param names Input names in evaluation order.
     */
    template<size_t N>
    expression_t(std::istream &line, const std::array<std::string_view, N> &names) {
      constexpr std::array<std::string_view, 8> ops {"+", "-", "*", "/", "min", "max", ">", "if"};
      int depth = 0;
      for (std::string token; line >> token;) {
        if (code.size() >= 64) {
          throw std::invalid_argument("expression too long");
        }
        const auto input = std::find(names.begin(), names.end(), token);
        const auto op = std::find(ops.begin(), ops.end(), token);
        if (input != names.end()) {
          code.push_back({-1 - static_cast<int>(input - names.begin()), 0});
          ++depth;
        } else if (op != ops.end()) {
          const int arity = token == "if" ? 3 : 2;
          if (depth < arity) {
            throw std::invalid_argument("missing operand");
          }
          depth -= arity - 1;
          code.push_back({1 + static_cast<int>(op - ops.begin()), 0});
        } else {
          double value {};
          const auto end = token.data() + token.size();
          const auto result = std::from_chars(token.data(), end, value);
          if (result.ec != std::errc {} || result.ptr != end || !std::isfinite(value)) {
            throw std::invalid_argument("invalid operand");
          }
          code.push_back({0, value});
          ++depth;
        }
      }
      if (depth != 1) {
        throw std::invalid_argument("expected one result");
      }
    }

    /**
     * @brief Evaluate without allocation, returning no value for undefined arithmetic.
     *
     * @param inputs Values in the order established at construction.
     * @return The computed value, or no value for an invalid operation.
     */
    template<size_t N>
    std::optional<double> run(const std::array<double, N> &inputs) const noexcept {
      double stack[64];
      size_t n = 0;
      for (const auto &item : code) {
        if (item.op <= 0) {
          const auto index = static_cast<size_t>(-1 - item.op);
          if (item.op && index >= N) {
            return {};
          }
          stack[n++] = item.op ? inputs[index] : item.literal;
        } else {
          const double b = stack[--n];
          auto &a = stack[n - 1];
          switch (item.op) {
            case 1:
              a += b;
              break;
            case 2:
              a -= b;
              break;
            case 3:
              a *= b;
              break;
            case 4:
              if (b == 0) {
                return {};
              }
              a /= b;
              break;
            case 5:
              a = std::min(a, b);
              break;
            case 6:
              a = std::max(a, b);
              break;
            case 7:
              a = a > b;
              break;
            case 8:
              --n;
              stack[n - 1] = stack[n - 1] ? a : b;
              break;
          }
        }
        if (!std::isfinite(stack[n - 1])) {
          return {};
        }
      }
      return stack[0];
    }
  };

  /** @brief Hot limits for automatic repair. Omission retains the original scheduler. */
  struct repair_policy_t {
    unsigned share = 0;  ///< Maximum resends per hundred original datagrams; zero disables adaptation.
    unsigned deadline = 45;  ///< Target from encoded frame to arrival, in milliseconds.
    unsigned preference = 4;  ///< Maximum milliseconds of preference for smaller repairs.
    unsigned streak = 3;  ///< Minimum successive failed recovery reports before an IDR.
  };

  /** @brief Immutable set of programs shared by frames and retained diagnostic windows. */
  struct modules_t {
    static constexpr std::array<std::string_view, 5> signals {"deficit", "repair", "delay", "backlog", "base"};  ///< Smoothed feedback, excess RTT in ms, queue pressure and configured FEC.
    static constexpr std::array<std::string_view, 8> controls {"deficit", "repair", "delay", "backlog", "base", "busy", "load", "phone_loss"};  ///< Signals, congestion, relative video load and recent client loss fraction.
    std::optional<expression_t> congestion;  ///< Congestion estimate in [0,1].
    std::optional<expression_t> smooth;  ///< Continuous fraction of the maximum frame spread.
    std::optional<expression_t> fec_pct;  ///< Target parity percentage for ordinary frames.
    std::optional<expression_t> fec_extra;  ///< Opt-in extra parity points without lowering the encoder bitrate.
    std::optional<expression_t> key_bonus;  ///< Extra percentage points for protected frames.
    static constexpr std::array<std::string_view, 7> network {"fps", "kbps", "bytes", "packets", "level", "auto_us", "max_batch"};  ///< Frame inputs.
    static constexpr std::array<std::string_view, 9> diagnostics {"sent", "failed", "dropped", "reports", "missing", "insufficient", "wait_ms", "waited", "skips"};  ///< Window inputs.
    std::string version = "original";  ///< Operator-selected build label.
    std::optional<expression_t> budget;  ///< Additional spread in microseconds, absent for original transport.
    std::optional<expression_t> batch;  ///< Optional batch size override.
    std::vector<std::pair<std::string, expression_t>> metrics;  ///< Additional diagnostic formulas.
    repair_policy_t recovery;  ///< Per-session scheduler settings sampled at frame boundaries.
    bool log = true;  ///< Emit completed windows to the local log.

    /**
     * @brief Apply the two user controls once per published policy, retaining repair and metrics.
     * @param pacing Enable the profile's spread or the built-in adaptive window.
     * @return Immutable transport settings without legacy percentage overrides.
     */
    std::shared_ptr<const modules_t> transport(bool pacing) const {
      auto out = std::make_shared<modules_t>(*this);
      out->fec_pct.reset();
      out->fec_extra.reset();
      out->key_bonus.reset();
      if (!pacing) {
        out->budget.reset();
        out->batch.reset();
        out->smooth.reset();
      } else if (!out->budget) {
        std::istringstream fallback("auto_us 3000 min");
        out->budget.emplace(fallback, network);
      }
      return out;
    }

    /**
     * @brief Accept only short labels safe to include in diagnostics.
     *
     * @param s Proposed module name.
     * @return True when the length and characters are allowed.
     */
    static bool label(const std::string &s) {
      return !s.empty() && s.size() <= 48 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
    }

    /**
     * @brief Validate the entire bundle before publishing either module.
     *
     * @param source Text of the complete policy bundle.
     * @return An immutable set of validated policies.
     * @throws std::invalid_argument If the policy syntax or a limit is invalid.
     */
    static std::shared_ptr<const modules_t> compile(const std::string &source) {
      auto out = std::make_shared<modules_t>();
      std::istringstream lines(source);
      bool header = false;
      bool mode = false;
      bool logging = false;
      for (std::string row; std::getline(lines, row);) {
        std::istringstream line(row);
        std::string key, name;
        if (!(line >> key) || key.starts_with('#')) {
          continue;
        }
        if (key == "v1" && !header && line >> name && label(name)) {
          out->version = name;
          header = true;
        } else if (key == "original" && !mode) {
          mode = true;
        } else if (key == "budget_us" && !mode) {
          out->budget.emplace(line, network);
          mode = true;
        } else if (key == "batch" && !out->batch) {
          out->batch.emplace(line, network);
        } else if (key == "congestion" && !out->congestion) {
          out->congestion.emplace(line, signals);
        } else if (key == "smooth" && !out->smooth) {
          out->smooth.emplace(line, controls);
        } else if (key == "fec_pct" && !out->fec_pct) {
          out->fec_pct.emplace(line, controls);
        } else if (key == "fec_extra" && !out->fec_extra) {
          out->fec_extra.emplace(line, controls);
        } else if (key == "key_bonus" && !out->key_bonus) {
          out->key_bonus.emplace(line, controls);
        } else if (key == "repair_auto" && !out->recovery.share) {
          auto &r = out->recovery;
          if (!(line >> r.share >> r.deadline >> r.preference >> r.streak) || r.share < 10 || r.share > 75 || r.deadline < 15 || r.deadline > 45 || r.preference > 12 || r.streak < 2 || r.streak > 30) {
            throw std::invalid_argument("invalid repair limits");
          }
        } else if (key == "log" && !logging && line >> name && (name == "on" || name == "off")) {
          out->log = name == "on";
          logging = true;
        } else if (key == "metric" && out->metrics.size() < 16 && line >> name && label(name) && std::none_of(out->metrics.begin(), out->metrics.end(), [&](const auto &m) {
                     return m.first == name;
                   })) {
          out->metrics.emplace_back(name, expression_t(line, diagnostics));
        } else {
          throw std::invalid_argument("invalid or duplicate directive");
        }
        if (line >> name) {
          throw std::invalid_argument("unexpected argument");
        }
      }
      if (!header || !mode || (!out->budget && (out->batch || out->smooth))) {
        throw std::invalid_argument("missing version or incompatible network mode");
      }
      return out;
    }

    /**
     * @brief Limit custom algorithms to a fraction of one frame and the existing packet cap.
     *
     * @param fps Negotiated video frame rate.
     * @param kbps Negotiated video bitrate in kilobits per second.
     * @param bytes Encoded frame size in bytes.
     * @param packets Number of datagrams for this frame.
     * @param level Current smoothing level.
     * @param automatic Duration selected by automatic pacing.
     * @param cap Maximum datagrams per batch.
     * @return Pacing duration and datagram limit per batch.
     */
    std::pair<std::chrono::microseconds, size_t> plan(double fps, int kbps, size_t bytes, size_t packets, unsigned level, std::chrono::microseconds automatic, size_t cap) const {
      using namespace std::chrono_literals;
      if (!budget) {
        return {0us, cap};
      }
      const std::array<double, 7> inputs {fps, double(kbps), double(bytes), double(packets), double(level), double(automatic.count()), double(cap)};
      const auto us = budget->run(inputs);
      const auto count = batch ? batch->run(inputs) : std::optional<double>(cap);
      if (!us || !count || *count < 1 || *us < 0) {
        return {0us, cap};
      }
      const auto duration = std::chrono::microseconds(static_cast<int>(std::min({*us, 12000.0, 720000.0 / std::max(1.0, fps)}) + 0.5));
      const auto groups = std::max<size_t>(1, duration.count() / 400);
      const auto limit = batch ? static_cast<size_t>(std::min(*count, double(cap))) : std::max<size_t>(4, (packets + groups - 1) / groups);
      return {duration, std::min(cap, limit)};
    }
  };

  /** @brief Single-writer publisher. In-flight frames retain their previous immutable bundle. */
  class registry_t {
    std::atomic<std::shared_ptr<const modules_t>> active {std::make_shared<modules_t>()};  ///< Current verified bundle.
    std::string seen;  ///< Last attempted content to avoid repeated parse errors.
    bool initialized = false;  ///< Distinguish first read from an unchanged empty file.

  public:
    /**
     * @brief Acquire one consistent version for the entire frame.
     *
     * @return A shared reference to the active policy bundle.
     */
    auto current() const {
      return active.load();
    }

    /**
     * @brief Read a bounded local file and publish only a complete valid update.
     *
     * @param path Local policy file to read.
     * @return True if a new bundle was published.
     * @throws std::invalid_argument If the new bundle exceeds the size limit or fails validation.
     */
    bool refresh(const std::filesystem::path &path) {
      std::ifstream input(path, std::ios::binary);
      if (!input) {
        return false;
      }
      std::array<char, 16385> source;
      input.read(source.data(), source.size());
      if (input.bad()) {
        return false;
      }
      const std::string_view contents {source.data(), static_cast<size_t>(input.gcount())};
      if (initialized && contents == seen) {
        return false;
      }
      initialized = true;
      seen = contents;
      if (seen.size() > 16384) {
        throw std::invalid_argument("bundle too large");
      }
      active.store(modules_t::compile(seen));
      return true;
    }
  };

  inline registry_t registry;  ///< Process-wide publisher shared across reconnects.
}  // namespace stream::live
