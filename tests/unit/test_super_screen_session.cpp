/**
 * @file tests/unit/test_super_screen_session.cpp
 * @brief Exercise GameStream display parameters, exclusivity and restoration.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <semaphore>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>

// local includes
#include <src/super_screen.h>
#include <src/super_screen_retry.h>
#include <src/super_screen_session.h>

namespace {
  using args_t = std::multimap<std::string, std::string>;
  using restore_result_t = super_screen::restore_result_t;
  using namespace std::chrono_literals;

  /** @brief An already cancelled HDR launch cannot replace the physical capture or downgrade an unrelated stream. */
  TEST(SuperScreenBackend, CancelledHdrLaunchKeepsNormalCaptureIndependent) {
    namespace backend = super_screen::backend;
    ASSERT_EQ(backend::capture_name(), std::string {});
    std::stop_source cancel;
    cancel.request_stop();
    EXPECT_FALSE(backend::apply({super_screen::mode_t::client, 3392, 2400, 120, true}, cancel.get_token()));
    EXPECT_EQ(backend::capture_name(true), std::string {});
    EXPECT_FALSE(backend::capture_hdr("physical").has_value());
    EXPECT_FALSE(backend::fallback_to_sdr("physical"));
    EXPECT_FALSE(backend::fallback_to_sdr());
    EXPECT_FALSE(backend::capture_hdr({}).has_value());
    EXPECT_EQ(backend::retry_restore(), restore_result_t::complete);
  }

  /** @brief Stop interrupts the scheduled delay and prevents new recovery jobs. */
  TEST(SuperScreenRecoveryWorker, ShutdownCancelsTheDelayedAttempt) {
    std::atomic<bool> attempted = false;
    super_screen::retry_worker_t worker(10s, [&] {
      attempted = true;
    });

    ASSERT_TRUE(worker.schedule());
    EXPECT_FALSE(worker.schedule());
    auto stopped = std::async(std::launch::async, [&] {
      worker.stop();
    });
    ASSERT_EQ(stopped.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(worker.schedule());
    EXPECT_FALSE(attempted.load());
  }

  /** @brief Recovery can request its next retry without holding the scheduler lock. */
  TEST(SuperScreenRecoveryWorker, RunningAttemptCanQueueOneSuccessor) {
    std::binary_semaphore done(0);
    int attempts = 0;
    bool queued = false, duplicate = true;
    super_screen::retry_worker_t worker(0s, [&] {
      if (++attempts == 1) {
        queued = worker.schedule();
        duplicate = worker.schedule();
      } else {
        done.release();
      }
    });

    ASSERT_TRUE(worker.schedule());
    EXPECT_TRUE(done.try_acquire_for(2s));
    worker.stop();
    EXPECT_EQ(attempts, 2);
    EXPECT_TRUE(queued);
    EXPECT_FALSE(duplicate);
  }

  /** @brief A persistent failure stops scheduling until a new explicit restoration request. */
  TEST(SuperScreenRecoveryWorker, BoundsRetriesAndRearmsOnDemand) {
    std::binary_semaphore done(0);
    unsigned attempts = 0;
    super_screen::retry_worker_t worker(0s, [&] {
      ++attempts;
      if (!worker.schedule()) {
        done.release();
      }
    });
    ASSERT_TRUE(worker.schedule());
    ASSERT_TRUE(done.try_acquire_for(2s));
    EXPECT_EQ(attempts, 6U);
    EXPECT_FALSE(worker.schedule());
    worker.reset_attempts();
    ASSERT_TRUE(worker.schedule());
    ASSERT_TRUE(done.try_acquire_for(2s));
    worker.stop();
    EXPECT_EQ(attempts, 12U);
  }

  /** @brief Display resources can be released after stop waits for an active recovery. */
  TEST(SuperScreenRecoveryWorker, ShutdownJoinsAnActiveAttempt) {
    std::binary_semaphore started(0), release(0);
    std::atomic<bool> finished = false;
    super_screen::retry_worker_t worker(0s, [&] {
      started.release();
      release.acquire();
      finished = true;
    });

    ASSERT_TRUE(worker.schedule());
    const auto entered = started.try_acquire_for(2s);
    if (!entered) {
      release.release();
    }
    ASSERT_TRUE(entered);
    auto stopped = std::async(std::launch::async, [&] {
      worker.stop();
    });
    EXPECT_EQ(stopped.wait_for(50ms), std::future_status::timeout);
    release.release();
    ASSERT_EQ(stopped.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(finished.load());
  }

  /** @brief Parse host settings independently from client dimensions. */
  TEST(SuperScreenProtocol, HostIgnoresDimensionsAndRequiresExplicitRefresh) {
    std::optional<super_screen::request_t> parsed;
    args_t args {{"sunshineSuperScreen", "1"}, {"superScreenMode", "host"}, {"superScreenWidth", "any"}};
    EXPECT_EQ(super_screen::parse(args, true, parsed).code, 400);
    args.emplace("superScreenHz", "1000");
    ASSERT_EQ(super_screen::parse(args, true, parsed).code, 200);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->mode, super_screen::mode_t::host);
    EXPECT_EQ(parsed->hz, 1000);
    EXPECT_EQ(parsed->width, 0);
    EXPECT_EQ(parsed->height, 0);
  }

  /** @brief Require bounded integers and exactly one occurrence of each relevant field. */
  TEST(SuperScreenProtocol, ValidatesExplicitDisplayParameters) {
    for (const std::string mode : {"client", "custom"}) {
      args_t args {{"sunshineSuperScreen", "1"}, {"superScreenMode", mode}, {"superScreenWidth", "16384"}, {"superScreenHeight", "1"}, {"superScreenHz", "1"}};
      std::optional<super_screen::request_t> parsed;
      ASSERT_EQ(super_screen::parse(args, true, parsed).code, 200);
      ASSERT_TRUE(parsed);
      EXPECT_EQ(parsed->width, 16384);
      EXPECT_EQ(parsed->height, 1);
      EXPECT_EQ(parsed->mode, mode == "client" ? super_screen::mode_t::client : super_screen::mode_t::custom);
      for (const auto &[key, value] : args) {
        auto duplicated = args;
        duplicated.emplace(key, value);
        EXPECT_EQ(super_screen::parse(duplicated, true, parsed).code, 400);
        auto missing = args;
        missing.erase(key);
        EXPECT_EQ(super_screen::parse(missing, true, parsed).code, 400);
      }
      for (const auto &bad : {"-1", "0", "1.5", "60Hz", " 60", "1001", "9999999999999"}) {
        args.find("superScreenHz")->second = bad;
        EXPECT_EQ(super_screen::parse(args, true, parsed).code, 400);
      }
      args.find("superScreenHz")->second = "60";
      args.find("superScreenWidth")->second = "16385";
      EXPECT_EQ(super_screen::parse(args, true, parsed).code, 400);
    }
  }

  /** @brief Legacy launch requests omit settings, while runtime commands require an explicit toggle. */
  TEST(SuperScreenProtocol, LegacyLaunchAndExplicitDisable) {
    std::optional<super_screen::request_t> parsed;
    args_t args;
    EXPECT_EQ(super_screen::parse(args, false, parsed).code, 200);
    EXPECT_FALSE(parsed);
    EXPECT_EQ(super_screen::parse(args, true, parsed).code, 400);
    args.emplace("sunshineSuperScreen", "0");
    EXPECT_EQ(super_screen::parse(args, true, parsed).code, 200);
    EXPECT_FALSE(parsed);
    args.find("sunshineSuperScreen")->second = "on";
    EXPECT_EQ(super_screen::parse(args, true, parsed).code, 400);
  }

  /** @brief Test backend and display ownership registry scoped to each test. */
  struct SuperScreenSessions: BaseTest {
    /** @brief Pause a simulated backend call while the test drives the session lifecycle. */
    struct gate_t {
      std::binary_semaphore entered {0};  ///< The backend is in the slow call.
      std::binary_semaphore proceed {0};  ///< Allow the backend call to finish.

      /** @brief Publish entry and wait for the test to release the call. */
      void wait() {
        entered.release();
        proceed.acquire();
      }
    };

    static inline bool available;  ///< Simulated driver availability.
    static inline bool apply_ok;  ///< Simulated mode application result.
    static inline bool apply_throws;  ///< Simulate an exception after touching the display.
    static inline bool restore_throws;  ///< Simulate an exception during restoration.
    static inline bool observed_hdr;  ///< HDR intent delivered to the simulated display.
    static inline bool observed_stop;  ///< Whether the backend saw cancellation before returning.
    static inline int applies;  ///< Number of mode application attempts.
    static inline int restores;  ///< Number of restoration attempts.
    static inline restore_result_t restore_result;  ///< Simulated topology restoration stage.
    static inline gate_t *apply_gate;  ///< Optional pause in mode application.
    static inline gate_t *restore_gate;  ///< Optional pause in restoration.
    super_screen::request_t display {super_screen::mode_t::host, 0, 0, 120};  ///< Test display settings.
    super_screen::sessions_t sessions {[] {
                                         return available;
                                       },
                                       [](const super_screen::request_t &request, std::stop_token stop) {
                                         observed_hdr = request.hdr;
                                         ++applies;
                                         if (auto *gate = std::exchange(apply_gate, nullptr)) {
                                           gate->wait();
                                         }
                                         observed_stop = stop.stop_requested();
                                         if (apply_throws) {
                                           throw std::runtime_error("Mode application failed");
                                         }
                                         return apply_ok;
                                       },
                                       restore};  ///< Registry using the simulated platform.

    /** @brief Simulate physical desktop and journal recovery. */
    static restore_result_t restore() {
      ++restores;
      if (auto *gate = std::exchange(restore_gate, nullptr)) {
        gate->wait();
      }
      if (restore_throws) {
        throw std::runtime_error("Layout restoration failed");
      }
      return restore_result;
    }

    /** @brief Reset backend outcomes before the test. */
    void SetUp() override {
      BaseTest::SetUp();
      available = apply_ok = true;
      apply_throws = restore_throws = observed_stop = observed_hdr = false;
      applies = restores = 0;
      restore_result = restore_result_t::complete;
      apply_gate = restore_gate = nullptr;
    }
  };

  /** @brief Viewers share only a connected owner's display and never trigger layout work. */
  TEST_F(SuperScreenSessions, ViewerLimitIncludesOwnerAndPendingReservations) {
    EXPECT_EQ(sessions.begin_viewer(2, "V", 2).code, 409);
    ASSERT_EQ(sessions.begin(1, "A", {}).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    EXPECT_FALSE(sessions.has_owner());
    EXPECT_EQ(sessions.begin_viewer(2, "V", 2).code, 409);
    ASSERT_EQ(sessions.update("A", display).code, 200);
    ASSERT_TRUE(sessions.has_owner());
    EXPECT_EQ(sessions.begin_viewer(2, "", 2).code, 403);
    EXPECT_EQ(sessions.begin_viewer(2, "V", 1).code, 409);
    EXPECT_EQ(sessions.begin_viewer(1, "V", 2).code, 409);
    ASSERT_EQ(sessions.begin_viewer(2, "V", 2).code, 200);
    EXPECT_EQ(sessions.begin_viewer(3, "W", 3).code, 409);
    ASSERT_TRUE(sessions.claim(2));
    sessions.connect(2);
    EXPECT_EQ(sessions.begin_viewer(3, "V", 3).code, 409);
    EXPECT_EQ(sessions.begin_viewer(3, "W", 2).code, 409);
    EXPECT_EQ(sessions.update("V", {}).code, 409);
    EXPECT_EQ(sessions.update("A", {}).code, 409);
    ASSERT_EQ(sessions.begin_viewer(3, "W", 3).code, 200);
    ASSERT_TRUE(sessions.retire_pending(3));
    sessions.end(3);
    sessions.end(2);
    EXPECT_EQ(applies, 1);
    EXPECT_EQ(restores, 0);
    ASSERT_EQ(sessions.begin_viewer(4, "V", 2).code, 200);
    sessions.disconnect(1);
    EXPECT_FALSE(sessions.has_owner());
    sessions.end(4);
    sessions.end(1);
    EXPECT_EQ(restores, 1);
  }

  /** @brief Live requests carry no HDR field and must inherit only their authenticated launch generation. */
  TEST_F(SuperScreenSessions, HdrSurvivesRotationRefreshAndReenableButNotAnSdrResume) {
    ASSERT_EQ(sessions.begin(1, "A", display, true).code, 200);
    EXPECT_TRUE(observed_hdr);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    display = {super_screen::mode_t::client, 2400, 3392, 120};
    ASSERT_EQ(sessions.update("A", display).code, 200);
    EXPECT_TRUE(observed_hdr);
    display = {super_screen::mode_t::custom, 3392, 2400, 60};
    ASSERT_EQ(sessions.update("A", display).code, 200);
    EXPECT_TRUE(observed_hdr);
    ASSERT_EQ(sessions.update("A", {}).code, 200);
    ASSERT_EQ(sessions.update("A", display).code, 200);
    EXPECT_TRUE(observed_hdr);
    ASSERT_TRUE(sessions.end(1));

    display.hdr = true;
    ASSERT_EQ(sessions.begin(2, "A", display, false).code, 200);
    EXPECT_FALSE(observed_hdr);
    ASSERT_TRUE(sessions.end(2));
  }

  /** @brief An ordinary stream can enter Super Screen later without taking HDR intent from a departing peer. */
  TEST_F(SuperScreenSessions, LateEnableUsesTheRemainingClientsHdrSetting) {
    ASSERT_EQ(sessions.begin(1, "A", {}).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    ASSERT_EQ(sessions.begin(2, "B", {}, true).code, 200);
    ASSERT_TRUE(sessions.claim(2));
    sessions.connect(2);
    EXPECT_EQ(applies, 0);
    ASSERT_TRUE(sessions.end(1));
    ASSERT_EQ(sessions.update("B", display).code, 200);
    EXPECT_TRUE(observed_hdr);
    EXPECT_TRUE(sessions.end(2));
  }

  /** @brief Only the connected owner may change the display, and old cleanup cannot undo a reconnect. */
  TEST_F(SuperScreenSessions, OwnershipFollowsAuthenticatedStreamGeneration) {
    EXPECT_EQ(sessions.update("A", display).code, 409);
    EXPECT_EQ(sessions.begin(1, "", display).code, 403);
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 409);
    EXPECT_EQ(sessions.update("A", {}).code, 403);
    ASSERT_TRUE(sessions.claim(1));
    EXPECT_FALSE(sessions.claim(1));
    sessions.end(1, true);
    EXPECT_EQ(restores, 0);
    sessions.connect(1);
    EXPECT_EQ(sessions.update("B", {}).code, 403);
    EXPECT_EQ(sessions.begin(2, "A", display).code, 409);
    auto same_display = display;
    same_display.width = 2560;
    EXPECT_EQ(sessions.update("A", same_display).code, 200);
    EXPECT_EQ(applies, 1);
    sessions.disconnect(1);
    sessions.connect(1);
    EXPECT_EQ(sessions.update("A", display).code, 403);
    EXPECT_TRUE(sessions.end(1));
    EXPECT_EQ(restores, 1);
    ASSERT_EQ(sessions.begin(2, "A", display).code, 200);
    EXPECT_TRUE(sessions.end(1));
    EXPECT_EQ(restores, 1);
    EXPECT_TRUE(sessions.end(2, true));
    EXPECT_EQ(restores, 2);
    EXPECT_FALSE(sessions.claim(2));
  }

  /** @brief Ordinary concurrent streams remain compatible, and the last client can enable a display. */
  TEST_F(SuperScreenSessions, OrdinaryStreamsKeepSharedDisplayUntilSoleOwnerEnables) {
    ASSERT_EQ(sessions.begin(1, "A", {}).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    EXPECT_EQ(sessions.begin(1, "A", {}).code, 409);
    EXPECT_EQ(sessions.begin(2, "B", display).code, 409);
    ASSERT_EQ(sessions.begin(2, "B", {}).code, 200);
    EXPECT_EQ(sessions.update("A", display).code, 409);
    ASSERT_TRUE(sessions.claim(2));
    sessions.connect(2);
    sessions.end(1);
    EXPECT_EQ(sessions.update("B", display).code, 200);
    EXPECT_EQ(sessions.update("B", {}).code, 200);
    EXPECT_EQ(sessions.update("B", {}).code, 200);
    EXPECT_EQ(restores, 1);
    sessions.end(2);
    EXPECT_EQ(restores, 1);
  }

  /** @brief Failed commands retain the previous lease, and teardown restoration retries before reconnecting. */
  TEST_F(SuperScreenSessions, RestoresAfterTimeoutAndRetriesFailedRestoration) {
    available = false;
    EXPECT_EQ(sessions.begin(1, "A", display).code, 503);
    available = true;
    apply_ok = false;
    restore_result = restore_result_t::failed;
    EXPECT_EQ(sessions.begin(1, "A", display).code, 503);
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 503);
    restore_result = restore_result_t::complete;
    apply_ok = true;
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    apply_ok = false;
    display.hz = 60;
    EXPECT_EQ(sessions.update("A", display).code, 503);
    restore_result = restore_result_t::failed;
    EXPECT_EQ(sessions.update("A", {}).code, 503);
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 409);
    EXPECT_FALSE(sessions.end(1));
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 503);
    restore_result = restore_result_t::complete;
    ASSERT_EQ(sessions.begin(2, "B", {}).code, 200);
    EXPECT_EQ(restores, 7);
    EXPECT_TRUE(sessions.end(2, true));
    EXPECT_EQ(restores, 7);
  }

  /** @brief A queued request cannot survive another intent or an ID reused by a reconnect. */
  TEST_F(SuperScreenSessions, QueuedUpdatesKeepTheirAuthenticatedGeneration) {
    ASSERT_EQ(sessions.begin(1, "A", {}).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    super_screen::sessions_t::update_ticket_t enable, disable, wrong_cert;
    ASSERT_EQ(sessions.prepare_update("A", display, enable).code, 200);
    EXPECT_EQ(sessions.prepare_update("B", {}, wrong_cert).code, 403);
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 409);
    ASSERT_EQ(sessions.prepare_update("A", {}, disable).code, 200);
    EXPECT_EQ(sessions.execute_update(enable).code, 409);
    EXPECT_EQ(sessions.execute_update(disable).code, 200);
    EXPECT_EQ(sessions.execute_update(disable).code, 409);
    EXPECT_EQ(applies, 0);

    ASSERT_EQ(sessions.prepare_update("A", display, enable).code, 200);
    sessions.disconnect(1);
    EXPECT_TRUE(sessions.end(1));
    ASSERT_EQ(sessions.begin(1, "B", {}).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    EXPECT_EQ(sessions.execute_update(enable).code, 409);
    EXPECT_EQ(sessions.update("A", display).code, 403);
    EXPECT_EQ(applies, 0);

    ASSERT_EQ(sessions.prepare_update("B", display, enable).code, 200);
    sessions.cancel_update(enable);
    EXPECT_EQ(sessions.execute_update(enable).code, 409);
    EXPECT_EQ(sessions.begin(2, "A", {}).code, 200);
    EXPECT_EQ(applies, 0);
  }

  /** @brief Disconnect invalidates an in-flight edit even when the driver returns a late success. */
  TEST_F(SuperScreenSessions, DisconnectCancelsSlowLiveUpdateAndKeepsReconnectExclusive) {
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);

    gate_t gate;
    apply_gate = &gate;
    display.hz = 60;
    auto update = std::async(std::launch::async, [&] {
      return sessions.update("A", display);
    });
    if (!gate.entered.try_acquire_for(5s)) {
      gate.proceed.release();
      update.wait();
      FAIL() << "The mode change did not reach the backend";
    }
    auto disconnect = std::async(std::launch::async, [&] {
      sessions.disconnect(1);
      return sessions.begin(2, "A", {}).code;
    });
    EXPECT_EQ(disconnect.wait_for(5s), std::future_status::ready);
    gate.proceed.release();
    EXPECT_EQ(disconnect.get(), 409);
    EXPECT_EQ(update.get().code, 409);
    EXPECT_TRUE(observed_stop);
    EXPECT_EQ(restores, 1);
    EXPECT_TRUE(sessions.end(1));
    ASSERT_EQ(sessions.begin(2, "B", display).code, 200);
    EXPECT_TRUE(sessions.end(1));
    EXPECT_EQ(restores, 1);
    EXPECT_TRUE(sessions.end(2, true));
    EXPECT_EQ(restores, 2);
  }

  /** @brief Launch remains unclaimable during a hardware change and after its cancellation. */
  TEST_F(SuperScreenSessions, SlowLaunchDoesNotAdmitAnnounceOrSurviveCancellation) {
    gate_t gate;
    apply_gate = &gate;
    auto launch = std::async(std::launch::async, [&] {
      return sessions.begin(1, "A", display);
    });
    if (!gate.entered.try_acquire_for(5s)) {
      gate.proceed.release();
      launch.wait();
      FAIL() << "The launch did not reach the backend";
    }
    auto disconnect = std::async(std::launch::async, [&] {
      const bool claimed = sessions.claim(1);
      sessions.disconnect(1);
      return claimed;
    });
    EXPECT_EQ(disconnect.wait_for(5s), std::future_status::ready);
    gate.proceed.release();
    EXPECT_FALSE(disconnect.get());
    EXPECT_EQ(launch.get().code, 409);
    EXPECT_TRUE(observed_stop);
    EXPECT_EQ(restores, 1);
    EXPECT_FALSE(sessions.claim(1));
    EXPECT_EQ(sessions.begin(1, "B", {}).code, 200);
  }

  /** @brief Admit disable while an older enable is still mutating the hardware. */
  TEST_F(SuperScreenSessions, DisableCancelsInFlightEnable) {
    ASSERT_EQ(sessions.begin(1, "A", {}).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);

    gate_t gate;
    apply_gate = &gate;
    auto enabling = std::async(std::launch::async, [&] {
      return sessions.update("A", display);
    });
    if (!gate.entered.try_acquire_for(5s)) {
      gate.proceed.release();
      enabling.wait();
      FAIL() << "Enable did not reach the backend";
    }
    super_screen::sessions_t::update_ticket_t disable;
    auto disabling = std::async(std::launch::async, [&] {
      return sessions.prepare_update("A", {}, disable);
    });
    EXPECT_EQ(disabling.wait_for(5s), std::future_status::ready);
    gate.proceed.release();
    EXPECT_EQ(disabling.get().code, 200);
    EXPECT_EQ(enabling.get().code, 409);
    EXPECT_TRUE(observed_stop);
    EXPECT_EQ(sessions.execute_update(disable).code, 200);
    EXPECT_EQ(applies, 1);
    EXPECT_EQ(restores, 1);
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 200);
  }

  /** @brief Shutdown retires an unclaimed launch before restoring its physical desktop. */
  TEST_F(SuperScreenSessions, PhysicalRecoveryLetsOrdinaryStreamsDeferPendingLayout) {
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    EXPECT_TRUE(sessions.retire_pending(1));
    EXPECT_FALSE(sessions.retire_pending(1));
    EXPECT_FALSE(sessions.claim(1));
    gate_t gate;
    restore_gate = &gate;
    restore_result = restore_result_t::physical_only;
    auto ending = std::async(std::launch::async, [&] {
      return sessions.end(1);
    });
    if (!gate.entered.try_acquire_for(5s)) {
      gate.proceed.release();
      ending.wait();
      FAIL() << "Teardown did not reach the backend";
    }
    auto reconnect = std::async(std::launch::async, [&] {
      return sessions.begin(2, "B", {}).code;
    });
    EXPECT_EQ(reconnect.wait_for(5s), std::future_status::ready);
    gate.proceed.release();
    EXPECT_EQ(reconnect.get(), 409);
    EXPECT_TRUE(ending.get());
    EXPECT_EQ(sessions.begin(2, "B", display).code, 503);
    ASSERT_EQ(sessions.begin(2, "B", {}).code, 200);
    ASSERT_TRUE(sessions.claim(2));
    sessions.connect(2);
    EXPECT_FALSE(sessions.retire_pending(2));
    restore_result = restore_result_t::complete;
    EXPECT_FALSE(sessions.try_background_restore(restore));
    EXPECT_EQ(restores, 2);
    EXPECT_TRUE(sessions.end(2));
    EXPECT_TRUE(sessions.try_background_restore(restore));
    EXPECT_EQ(restores, 3);
    EXPECT_EQ(sessions.begin(3, "C", display).code, 200);
  }

  /** @brief An exclusive reconnect retains the original layout until the missing monitors return. */
  TEST_F(SuperScreenSessions, ReconnectWhileOriginalMonitorsAreUnavailable) {
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    restore_result = restore_result_t::originals_missing;
    EXPECT_FALSE(sessions.end(1));
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 503);
    ASSERT_EQ(sessions.begin(2, "B", display).code, 200);
    ASSERT_TRUE(sessions.claim(2));
    sessions.connect(2);
    EXPECT_FALSE(sessions.try_background_restore(restore));
    EXPECT_EQ(sessions.begin(3, "C", {}).code, 409);
    restore_result = restore_result_t::complete;
    EXPECT_TRUE(sessions.end(2));
    EXPECT_EQ(sessions.begin(3, "C", {}).code, 200);
  }

  /** @brief A replacement desktop allows ordinary capture and a subsequent exclusive reconnect. */
  TEST_F(SuperScreenSessions, ReplacementDesktopSupportsOrdinaryAndExclusiveReconnect) {
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    restore_result = restore_result_t::replacement_desktop;
    EXPECT_TRUE(sessions.end(1));
    ASSERT_EQ(sessions.begin(2, "B", {}).code, 200);
    EXPECT_TRUE(sessions.end(2));
    ASSERT_EQ(sessions.begin(3, "B", display).code, 200);
    EXPECT_TRUE(sessions.end(3));
  }

  /** @brief An authenticated owner can disable immediately and retry its remaining layout. */
  TEST_F(SuperScreenSessions, DisableSucceedsWhenPhysicalCaptureIsReady) {
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    restore_result = restore_result_t::physical_only;
    const auto first_disable = sessions.update("A", {});
    EXPECT_EQ(first_disable.code, 200);
    EXPECT_STRNE(first_disable.message, "");
    EXPECT_EQ(restores, 1);
    EXPECT_EQ(sessions.update("B", {}).code, 403);
    EXPECT_EQ(restores, 1);
    EXPECT_EQ(sessions.update("A", {}).code, 200);
    EXPECT_EQ(restores, 2);

    restore_result = restore_result_t::complete;
    const auto complete = sessions.update("A", {});
    EXPECT_EQ(complete.code, 200);
    EXPECT_STREQ(complete.message, "");
    EXPECT_EQ(restores, 3);
    EXPECT_EQ(sessions.update("A", {}).code, 200);
    EXPECT_EQ(restores, 3);
  }

  /** @brief Background layout restoration waits for ordinary peers and already admitted updates. */
  TEST_F(SuperScreenSessions, OriginalOwnerAllowsBackgroundRecoveryWhenAlone) {
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    restore_result = restore_result_t::physical_only;
    ASSERT_EQ(sessions.update("A", {}).code, 200);
    ASSERT_EQ(sessions.begin(2, "B", {}).code, 200);
    ASSERT_TRUE(sessions.claim(2));
    sessions.connect(2);
    restore_result = restore_result_t::complete;
    EXPECT_FALSE(sessions.try_background_restore(restore));
    EXPECT_EQ(sessions.update("A", {}).code, 409);
    EXPECT_EQ(restores, 1);
    EXPECT_TRUE(sessions.end(2));

    super_screen::sessions_t::update_ticket_t enable;
    ASSERT_EQ(sessions.prepare_update("A", display, enable).code, 200);
    EXPECT_FALSE(sessions.try_background_restore(restore));
    EXPECT_EQ(restores, 1);
    sessions.cancel_update(enable);
    restore_result = restore_result_t::failed;
    EXPECT_FALSE(sessions.try_background_restore(restore));
    EXPECT_EQ(restores, 2);
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 409);
    restore_result = restore_result_t::complete;
    EXPECT_TRUE(sessions.try_background_restore(restore));
    EXPECT_EQ(restores, 3);
    EXPECT_EQ(sessions.update("A", {}).code, 200);
    EXPECT_EQ(restores, 3);
  }

  /** @brief An ordinary peer does not inherit layout recovery authority when the prior owner leaves. */
  TEST_F(SuperScreenSessions, PendingLayoutDoesNotTransferToOrdinaryPeer) {
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    restore_result = restore_result_t::physical_only;
    ASSERT_EQ(sessions.update("A", {}).code, 200);
    ASSERT_EQ(sessions.begin(2, "B", {}).code, 200);
    ASSERT_TRUE(sessions.claim(2));
    sessions.connect(2);
    EXPECT_TRUE(sessions.end(1));

    restore_result = restore_result_t::complete;
    EXPECT_FALSE(sessions.try_background_restore(restore));
    EXPECT_EQ(sessions.update("B", {}).code, 200);
    EXPECT_EQ(restores, 1);
    EXPECT_TRUE(sessions.end(2));
    EXPECT_TRUE(sessions.try_background_restore(restore));
    EXPECT_EQ(restores, 2);
  }

  /** @brief An admitted update evaluates the desktop once the running recovery releases it. */
  TEST_F(SuperScreenSessions, UpdateCanQueueWhileBackgroundRecoveryHoldsTheDesktop) {
    ASSERT_EQ(sessions.begin(1, "A", display).code, 200);
    ASSERT_TRUE(sessions.claim(1));
    sessions.connect(1);
    restore_result = restore_result_t::physical_only;
    ASSERT_EQ(sessions.update("A", {}).code, 200);

    gate_t gate;
    restore_gate = &gate;
    restore_result = restore_result_t::complete;
    auto recovery = std::async(std::launch::async, [&] {
      return sessions.try_background_restore(restore);
    });
    if (!gate.entered.try_acquire_for(5s)) {
      gate.proceed.release();
      recovery.wait();
      FAIL() << "Background recovery did not reach the backend";
    }
    super_screen::sessions_t::update_ticket_t enable;
    auto admission = std::async(std::launch::async, [&] {
      EXPECT_EQ(sessions.begin(2, "B", {}).code, 409);
      return sessions.prepare_update("A", display, enable);
    });
    EXPECT_EQ(admission.wait_for(5s), std::future_status::ready);
    gate.proceed.release();
    ASSERT_EQ(admission.get().code, 200);
    EXPECT_TRUE(recovery.get());
    EXPECT_EQ(sessions.execute_update(enable).code, 200);
    EXPECT_EQ(restores, 2);
    EXPECT_EQ(applies, 2);
  }

  /** @brief Driver exceptions leave cleanup ownership available for a later recovery attempt. */
  TEST_F(SuperScreenSessions, BackendExceptionsDoNotStrandLaunchOrLease) {
    apply_throws = restore_throws = true;
    EXPECT_EQ(sessions.begin(1, "A", display).code, 503);
    EXPECT_FALSE(sessions.claim(1));
    EXPECT_EQ(sessions.begin(2, "B", {}).code, 503);
    apply_throws = restore_throws = false;
    ASSERT_EQ(sessions.begin(2, "B", {}).code, 200);
    ASSERT_TRUE(sessions.claim(2));
    sessions.connect(2);
    EXPECT_EQ(sessions.update("B", display).code, 200);
    apply_throws = true;
    display.hz = 60;
    EXPECT_EQ(sessions.update("B", display).code, 503);
    EXPECT_EQ(restores, 4);
    EXPECT_TRUE(sessions.end(2));
    EXPECT_EQ(restores, 4);
  }
}  // namespace
