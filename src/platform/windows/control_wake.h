/**
 * @file src/platform/windows/control_wake.h
 * @brief Wait for a new encoder snapshot or incoming ENet traffic without polling the GPU.
 */
#pragma once

// platform includes
#include <windows.h>
#include <winsock2.h>

// local includes
#include "src/utility.h"

namespace platf {
  /** @brief Wake a single ENet owner from another thread without touching the peer or cipher. */
  class control_wake_t {
  public:
    /**
     * @brief Bind once, before workers start. The nonblocking socket must outlive all waits.
     *
     * @param socket Nonblocking socket used by the control worker.
     * @return True when both wake events are ready.
     */
    bool init(SOCKET socket) {
      input.reset(WSACreateEvent());
      work.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
      if (!input || !work || WSAEventSelect(socket, input.get(), FD_READ) == SOCKET_ERROR) {
        input.reset();
        work.reset();
        return false;
      }
      return true;
    }

    /** @brief Coalesce successive updates into one wakeup. The mailbox always has the latest data. */
    void notify() {
      if (work) {
        SetEvent(work.get());
      }
    }

    /** @brief Whether an event-driven wait is available. */
    explicit operator bool() const {
      return work != nullptr;
    }

    /**
     * @brief Wait for a queued update or socket input. Return false on a timeout or wait failure.
     *
     * @param socket Socket registered during initialization.
     * @return True when a producer or the socket signals work.
     */
    bool wait(SOCKET socket) {
      HANDLE events[] {work.get(), input.get()};
      const auto status = WaitForMultipleObjects(2, events, FALSE, 8);
      if (status == WAIT_OBJECT_0 + 1) {
        WSANETWORKEVENTS network {};
        return WSAEnumNetworkEvents(socket, input.get(), &network) == 0;
      }
      return status == WAIT_OBJECT_0;
    }

  private:
    util::safe_ptr_v2<void, BOOL, &CloseHandle> input, work;  ///< Read-ready event and auto-reset producer notification.
  };
}  // namespace platf
