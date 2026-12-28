/**
 * @file src/super_screen_retry.h
 * @brief Dedicated delayed worker for recovering the Super Screen desktop.
 */
#pragma once

// standard includes
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace super_screen {
  /** @brief Run at most one queued display recovery on a dedicated worker. */
  class retry_worker_t {
  public:
    /**
     * @brief Initialize the retry worker without starting a thread until needed.
     * @param delay How long to wait before running a newly queued attempt.
     * @param attempt Recovery callback. It may schedule another attempt.
     */
    retry_worker_t(std::chrono::steady_clock::duration delay, std::function<void()> attempt):
        delay_(delay),
        attempt_(std::move(attempt)) {}

    /** @brief Release the worker before destroying its callback and synchronization state. */
    ~retry_worker_t() {
      stop();
    }

    /** @brief Start a fresh bounded recovery window on explicit user or session activity. */
    void reset_attempts() {
      std::lock_guard lock {mutex_};
      attempts_ = deadline_ ? 1 : 0;
    }

    /**
     * @brief Queue one recovery after the configured delay and report whether it was newly queued.
     *
     * @return True if a new recovery deadline was set.
     */
    bool schedule() {
      std::lock_guard lock {mutex_};
      if (stopped_ || deadline_ || attempts_ >= 6) {
        return false;
      }
      if (!worker_.joinable()) {
        worker_ = std::jthread([this](std::stop_token stop) {
          run(stop);
        });
      }
      ++attempts_;
      deadline_ = std::chrono::steady_clock::now() + delay_;
      wake_.notify_one();
      return true;
    }

    /** @brief Reject new work, cancel the wait and join any in-progress recovery. */
    void stop() {
      std::call_once(stop_once_, [this] {
        {
          std::lock_guard lock {mutex_};
          stopped_ = true;
          deadline_.reset();
        }
        if (worker_.joinable()) {
          worker_.request_stop();
          worker_.join();
        }
      });
    }

  private:
    /** @brief Release the queue lock before the callback acquires display or session locks. */
    void run(std::stop_token stop) {
      std::unique_lock lock {mutex_};
      while (wake_.wait(lock, stop, [this] {
        return deadline_.has_value();
      })) {
        const auto deadline = *deadline_;
        wake_.wait_until(lock, stop, deadline, [this] {
          return stopped_;
        });
        if (stopped_ || stop.stop_requested()) {
          return;
        }
        deadline_.reset();
        lock.unlock();
        attempt_();
        lock.lock();
      }
    }

    std::chrono::steady_clock::duration delay_;  ///< Time before a pending retry runs.
    std::function<void()> attempt_;  ///< Display recovery invoked without the queue lock.
    std::mutex mutex_;  ///< Protects shutdown admission and the one pending deadline.
    std::condition_variable_any wake_;  ///< Wakes the worker for submissions and stop requests.
    std::optional<std::chrono::steady_clock::time_point> deadline_;  ///< Deadline of the only queued retry.
    unsigned attempts_ {};  ///< Count queued deadlines, including retries denied by a busy session.
    bool stopped_ = false;  ///< Rejects submitted work after shutdown begins.
    std::once_flag stop_once_;  ///< Ensures all stop callers wait for the same join.
    std::jthread worker_;  ///< Worker created on the first successful submission.
  };
}  // namespace super_screen
