/**
 * @file tests/unit/test_nvhttp_https.cpp
 * @brief Verify HTTPS callbacks retain the guard protecting server lifetime.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <optional>
#include <thread>

// lib includes
#include <Simple-Web-Server/client_https.hpp>

// local includes
#include <src/config.h>
#include <src/crypto.h>
#include <src/nvhttp.h>
#include <src/super_screen_session.h>

namespace {
  using namespace std::chrono_literals;
  using boost::asio::ip::tcp;

  /**
   * @brief Run real HTTPS callbacks against an isolated loopback listener.
   */
  struct HttpsHandlerLifetimeTest: BaseTest {
    /**
     * @brief Create credentials and start the production HTTPS accept handler.
     */
    void SetUp() override {
      BaseTest::SetUp();
      prepare_server();
      server->io_service = std::make_shared<boost::asio::io_context>();
      server->start([this](unsigned short assigned_port) {
        port = assigned_port;
      });
      server->io_service->poll();
      ASSERT_NE(port, 0);
    }

    /** @brief Prepare server credentials and the listener without starting its I/O context. */
    void prepare_server() {
      const auto credentials = crypto::gen_creds("Sunshine HTTPS lifetime test", 2048);
      certificate_file = std::filesystem::path {SUNSHINE_TEST_BIN_DIR} / "https_lifetime_cert.pem";
      private_key_file = std::filesystem::path {SUNSHINE_TEST_BIN_DIR} / "https_lifetime_key.pem";
      std::ofstream {certificate_file} << credentials.x509;
      std::ofstream {private_key_file} << credentials.pkey;

      server = nvhttp::test_support::make_https_server(certificate_file.string(), private_key_file.string(), handler_scope, [this](std::string name) {
        observed_identity = std::move(name);
      });
      server->config.address = "127.0.0.1";
      server->config.port = 0;
    }

    /**
     * @brief Drain canceled callbacks and remove the generated credentials.
     */
    void TearDown() override {
      if (server) {
        server->stop();
        server->io_service->restart();
        server->io_service->poll();
        server.reset();
      }
      if (stop_thread.joinable()) {
        stop_thread.join();
      }
      std::error_code cleanup_error;
      std::filesystem::remove(certificate_file, cleanup_error);
      std::filesystem::remove(private_key_file, cleanup_error);
      BaseTest::TearDown();
    }

    /**
     * @brief Check that stopping the scope runner waits until the error callback exits.
     *
     * @param callback_error Error delivered by the real accept or TLS handshake operation.
     */
    void check_handler_guard(const boost::system::error_code &callback_error) {
      EXPECT_TRUE(callback_error);
      ++error_callbacks;
      std::promise<void> stopping;
      auto stopping_future = stopping.get_future();
      std::promise<void> stopped;
      stopped_future = stopped.get_future();
      stop_thread = std::jthread([this, stopping = std::move(stopping), stopped = std::move(stopped)]() mutable {
        stopping.set_value();
        handler_scope->stop();
        stopped.set_value();
      });
      stopping_future.wait();
      EXPECT_EQ(stopped_future.wait_for(50ms), std::future_status::timeout);
    }

    std::unique_ptr<SimpleWeb::ServerBase<nvhttp::SunshineHTTPS>> server;  ///< Server running production accept and handshake callbacks.
    std::shared_ptr<SimpleWeb::ScopeRunner> handler_scope;  ///< Guard used by the server destructor.
    std::jthread stop_thread;  ///< Concurrent attempt to stop the handler scope.
    std::future<void> stopped_future;  ///< Signals that all callback guards have been released.
    std::optional<std::string> observed_identity;  ///< Name reported by the request-bound identity lookup.
    unsigned short port = 0;  ///< Assigned loopback port.
    int error_callbacks = 0;  ///< Number of errors delivered while testing a handler.
    std::filesystem::path certificate_file;  ///< Generated server certificate.
    std::filesystem::path private_key_file;  ///< Generated server private key.
  };

  /** @brief Provide a cancellable fake display operation without touching real monitors. */
  struct DeferredScreenRequestTest: HttpsHandlerLifetimeTest {
    /** @brief Expose the fake display backend on this fixture's loopback HTTPS listener. */
    void SetUp() override {
      BaseTest::SetUp();
      prepare_server();
      active = this;
      nvhttp::test_support::install_screen_route(
        *server,
        sessions,
        "test-client",
        [this] {
          sessions.disconnect(1);
          sessions.end(1);
          cancel_stage = 1;
        },
        [this] {
          int stopped = 1;
          cancel_stage.compare_exchange_strong(stopped, 2);
        }
      );
      server->resource["^/ping$"]["GET"] = [](auto response, auto) {
        response->write("ok");
      };
      ASSERT_EQ(sessions.begin(1, "test-client", {}).code, 200);
      ASSERT_TRUE(sessions.claim(1));
      sessions.connect(1);

      auto listener_ready = listening.get_future();
      io_thread = std::jthread([this] {
        server->start([this](unsigned short assigned_port) {
          listening.set_value(assigned_port);
        });
      });
      ASSERT_EQ(listener_ready.wait_for(2s), std::future_status::ready);
      port = listener_ready.get();
      ASSERT_NE(port, 0);
    }

    /** @brief Destroy the HTTPS worker before its fake display backend. */
    void TearDown() override {
      stop_listener();
      HttpsHandlerLifetimeTest::TearDown();
      active = nullptr;
    }

    /** @brief Stop the default internally owned I/O context and join its listener thread. */
    void stop_listener() {
      if (io_thread.joinable()) {
        server->stop();
        io_thread.join();
      }
    }

    /** @brief Send a request using an independent TLS connection. */
    std::string request(const std::string &target) {
      SimpleWeb::Client<SimpleWeb::HTTPS> client("127.0.0.1:" + std::to_string(port), false, certificate_file.string(), private_key_file.string());
      client.config.timeout = 3;
      return client.request("GET", target)->content.string();
    }

    /** @brief Simulate an installed display backend. */
    static bool available() {
      return true;
    }

    /** @brief Wait until another request or server teardown cancels the display operation. */
    static bool apply(const super_screen::request_t &, std::stop_token stop) {
      active->applying.set_value();
      std::condition_variable_any wake;
      std::mutex mutex;
      std::unique_lock lock {mutex};
      wake.wait(lock, stop, [] {
        return false;
      });
      active->apply_interrupted = stop.stop_requested();
      return false;
    }

    /** @brief Simulate successful display recovery. */
    static super_screen::restore_result_t restore() {
      return super_screen::restore_result_t::complete;
    }

    static inline DeferredScreenRequestTest *active = nullptr;  ///< Fixture used by the fake backend callbacks.
    std::promise<void> applying;  ///< Signals that the display worker entered the slow operation.
    std::atomic<bool> apply_interrupted {false};  ///< Records the stop signal observed by the backend.
    std::promise<unsigned short> listening;  ///< Assigned port from the normal HTTPS start callback.
    std::atomic<int> cancel_stage {0};  ///< Tracks stream teardown followed by app cleanup.
    super_screen::sessions_t sessions {available, apply, restore};  ///< Isolated generation registry.
    std::jthread io_thread;  ///< Runs the server's internal I/O context.
  };

  /** @brief A slow display change leaves HTTPS available and responds after it is superseded. */
  /** @brief The shared launch/resume handler must retain each route's legacy error fields. */
  TEST_F(DeferredScreenRequestTest, PreservesStartRouteValidationAndCancellation) {
    const auto missing = request("/launch");
    EXPECT_NE(missing.find("status_code=\"400\""), std::string::npos);
    EXPECT_NE(missing.find("<resume>0</resume>"), std::string::npos);
    const auto idle = request("/resume");
    EXPECT_NE(idle.find("status_code=\"503\""), std::string::npos);
    EXPECT_NE(idle.find("<resume>0</resume>"), std::string::npos);
    const auto launching = request("/launch?cancel=1");
    EXPECT_NE(launching.find("status_code=\"409\""), std::string::npos);
    EXPECT_NE(launching.find("<gamesession>0</gamesession>"), std::string::npos);
    const auto resuming = request("/resume?cancel=1");
    EXPECT_NE(resuming.find("status_code=\"409\""), std::string::npos);
    EXPECT_NE(resuming.find("<resume>0</resume>"), std::string::npos);
  }

  TEST_F(DeferredScreenRequestTest, SlowDisplayChangeLeavesOtherConnectionsResponsive) {
    auto started = applying.get_future();
    auto enable = std::async(std::launch::async, [this] {
      return request("/superscreen?sunshineSuperScreen=1&superScreenMode=host&superScreenHz=60");
    });
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(enable.wait_for(0s), std::future_status::timeout);
    EXPECT_EQ(request("/ping"), "ok");
    const auto disable = request("/superscreen?sunshineSuperScreen=0");
    EXPECT_NE(disable.find("status_code=\"200\""), std::string::npos);
    ASSERT_EQ(enable.wait_for(2s), std::future_status::ready);
    EXPECT_NE(enable.get().find("status_code=\"409\""), std::string::npos);
  }

  /** @brief Destroying the listener cancels a deferred response before its socket context is released. */
  TEST_F(DeferredScreenRequestTest, ServerDestructionInterruptsPendingDisplayChange) {
    const auto executor = server->io_service;
    auto started = applying.get_future();

    namespace ssl = boost::asio::ssl;
    boost::asio::io_context client_io;
    ssl::context context {ssl::context::tls_client};
    context.use_certificate_chain_file(certificate_file.string());
    context.use_private_key_file(private_key_file.string(), ssl::context::pem);
    ssl::stream<tcp::socket> socket {client_io, context};
    socket.lowest_layer().connect({boost::asio::ip::address_v4::loopback(), port});
    socket.handshake(ssl::stream_base::client);
    const std::string enable = "GET /superscreen?sunshineSuperScreen=1&superScreenMode=host&superScreenHz=60 HTTP/1.1\r\nHost: localhost\r\n\r\n";
    boost::asio::write(socket, boost::asio::buffer(enable));
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);

    // Observe the original connection directly. Simple-Web-Server's client retries a failed header read on a new socket.
    char reply;
    std::optional<boost::system::error_code> close_error;
    std::size_t received = 0;
    socket.async_read_some(boost::asio::buffer(&reply, 1), [&](const auto &error, std::size_t bytes) {
      close_error = error;
      received = bytes;
    });
    client_io.poll();
    ASSERT_FALSE(close_error.has_value());

    stop_listener();
    server.reset();
    EXPECT_TRUE(apply_interrupted.load());
    executor->restart();
    executor->poll();

    client_io.restart();
    client_io.run_for(2s);
    ASSERT_TRUE(close_error.has_value());
    EXPECT_EQ(received, 0);
    EXPECT_TRUE(*close_error == boost::asio::error::eof || *close_error == ssl::error::stream_truncated || *close_error == boost::asio::error::connection_reset)
      << close_error->message();
  }

  /** @brief Cancellation can finish while the active display update is waiting for a stop signal. */
  TEST_F(DeferredScreenRequestTest, CancelInterruptsPendingDisplayChange) {
    auto started = applying.get_future();
    auto enable = std::async(std::launch::async, [this] {
      return request("/superscreen?sunshineSuperScreen=1&superScreenMode=host&superScreenHz=60");
    });
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);
    const auto cancelled = request("/cancel");
    EXPECT_NE(cancelled.find("status_code=\"200\""), std::string::npos);
    EXPECT_NE(cancelled.find("<cancel>1</cancel>"), std::string::npos);
    ASSERT_EQ(enable.wait_for(2s), std::future_status::ready);
    EXPECT_NE(enable.get().find("status_code=\"409\""), std::string::npos);
    EXPECT_NE(request("/superscreen?sunshineSuperScreen=0").find("status_code=\"409\""), std::string::npos);
  }

  /** @brief Ordinary cancellation responds only after stream teardown and app cleanup retain their order. */
  TEST_F(DeferredScreenRequestTest, CancelWaitsForCleanupWithoutDisplayChanges) {
    const auto cancelled = request("/cancel");
    EXPECT_NE(cancelled.find("status_code=\"200\""), std::string::npos);
    EXPECT_NE(cancelled.find("<cancel>1</cancel>"), std::string::npos);
    EXPECT_EQ(cancel_stage.load(), 2);
  }

  /** @brief Later TLS handshakes cannot change the owner of a request on an earlier connection. */
  TEST_F(HttpsHandlerLifetimeTest, InterleavedConnectionsRetainTheirOwnClientIdentity) {
    const auto first = crypto::gen_creds("First Moonlight client", 2048);
    const auto second = crypto::gen_creds("Second Moonlight client", 2048);
    const auto fresh = static_cast<bool>(config::sunshine.flags[config::flag::FRESH_STATE]);
    config::sunshine.flags[config::flag::FRESH_STATE] = true;
    nvhttp::test_support::reset_client_state();
    auto cleanup = util::fail_guard([fresh] {
      nvhttp::test_support::reset_client_state();
      config::sunshine.flags[config::flag::FRESH_STATE] = fresh;
    });
    ASSERT_FALSE(nvhttp::test_support::add_client("first", first.x509, true).empty());
    ASSERT_FALSE(nvhttp::test_support::add_client("second", second.x509, true).empty());

    namespace ssl = boost::asio::ssl;
    ssl::context first_context(ssl::context::tls_client), second_context(ssl::context::tls_client);
    auto connect = [&](const crypto::creds_t &credentials, ssl::context &context) {
      context.use_certificate_chain(boost::asio::buffer(credentials.x509));
      context.use_private_key(boost::asio::buffer(credentials.pkey), ssl::context::pem);
      auto client = std::make_unique<ssl::stream<tcp::socket>>(*server->io_service, context);
      client->lowest_layer().connect({boost::asio::ip::address_v4::loopback(), port});
      auto completed = std::make_shared<std::optional<boost::system::error_code>>();
      client->async_handshake(ssl::stream_base::client, [completed](const auto &ec) {
        *completed = ec;
      });
      const auto until = std::chrono::steady_clock::now() + 5s;
      while (!*completed && server->io_service->run_one_until(until)) {}
      return *completed && !**completed ? std::move(client) : nullptr;
    };

    auto first_socket = connect(first, first_context);
    ASSERT_TRUE(first_socket);
    auto second_socket = connect(second, second_context);
    ASSERT_TRUE(second_socket);
    const std::string get = "GET /identity HTTP/1.1\r\nHost: localhost\r\n\r\n";
    auto read_identity = [&](auto &socket) {
      observed_identity.reset();
      boost::asio::write(*socket, boost::asio::buffer(get));
      const auto until = std::chrono::steady_clock::now() + 5s;
      while (!observed_identity && server->io_service->run_one_until(until)) {}
      return observed_identity.value_or("");
    };
    EXPECT_EQ(read_identity(second_socket), "second");
    EXPECT_EQ(read_identity(first_socket), "first");
    EXPECT_EQ(read_identity(second_socket), "second");
  }

  /**
   * @brief Canceling a pending accept holds the server guard through its error callback.
   */
  TEST_F(HttpsHandlerLifetimeTest, AcceptErrorRetainsGuardUntilCallbackReturns) {
    server->on_error = [this](auto, const auto &callback_error) {
      check_handler_guard(callback_error);
    };
    server->stop();
    server->io_service->run_for(2s);
    ASSERT_EQ(error_callbacks, 1);
    ASSERT_TRUE(stopped_future.valid());
    EXPECT_EQ(stopped_future.wait_for(2s), std::future_status::ready);
  }

  /**
   * @brief A failed TLS handshake holds the server guard through its error callback.
   */
  TEST_F(HttpsHandlerLifetimeTest, HandshakeErrorRetainsGuardUntilCallbackReturns) {
    server->on_error = [this](auto, const auto &callback_error) {
      check_handler_guard(callback_error);
    };
    boost::asio::io_context client_io;
    tcp::socket client {client_io};
    client.connect({boost::asio::ip::address_v4::loopback(), port});
    client.close();
    server->io_service->run_for(2s);
    ASSERT_EQ(error_callbacks, 1);
    ASSERT_TRUE(stopped_future.valid());
    EXPECT_EQ(stopped_future.wait_for(2s), std::future_status::ready);
  }

  /**
   * @brief A stopped server scope prevents a canceled accept from dispatching an error.
   */
  TEST_F(HttpsHandlerLifetimeTest, StoppedScopeSkipsAcceptCallback) {
    server->on_error = [this](auto, const auto &) {
      ++error_callbacks;
    };
    handler_scope->stop();
    server->stop();
    server->io_service->run_for(2s);
    EXPECT_EQ(error_callbacks, 0);
  }

  /**
   * @brief A stopped server scope prevents an outstanding handshake from dispatching an error.
   */
  TEST_F(HttpsHandlerLifetimeTest, StoppedScopeSkipsHandshakeCallback) {
    server->on_error = [this](auto, const auto &) {
      ++error_callbacks;
    };
    boost::asio::io_context client_io;
    tcp::socket client {client_io};
    client.connect({boost::asio::ip::address_v4::loopback(), port});
    server->io_service->poll();
    handler_scope->stop();
    client.close();
    server->io_service->run_for(2s);
    EXPECT_EQ(error_callbacks, 0);
  }
}  // namespace
