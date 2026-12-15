/**
 * @file src/local_update_fragments.h
 * @brief Frame lossless screen updates for independently authenticated control datagrams.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

// lib includes
#include <boost/endian/conversion.hpp>

// local includes
#include "video_idle.h"

namespace stream {
  /** @brief Immutable layout for one logical drawing, shared by first send and selective repair. */
  struct local_update_fragments_t {
    using update_t = video::local_update_t;  ///< Logical body prepared by the encoder.
    static constexpr unsigned header = update_t::adaptive_header;  ///< Per-packet metadata.
    static constexpr unsigned overhead = 100;  ///< IPv6, UDP, ENet and authenticated control allowance.
    static constexpr unsigned envelope = 28;  ///< Control header, encrypted prefix and GCM tag.
    unsigned count = 0;  ///< Data fragments, or zero for an invalid layout.
    unsigned stride = 0;  ///< Payload bytes per full fragment.
    unsigned length = 0;  ///< Total unpadded data bytes.
    bool parity = false;  ///< Optional XOR over zero-padded data fragments.

    /**
     * @brief Partition evenly to avoid a near-empty tail and exceeding the actual ENet MTU.
     *
     * @param size Encoded update size including its header.
     * @param limit Allowed bytes per message including the header.
     * @param protect Whether to add XOR parity for fragmented data.
     * @return The fragment layout, with zero count if the update cannot fit.
     */
    static local_update_fragments_t plan(unsigned size, unsigned limit, bool protect) {
      if (size < header || size > header + update_t::packed_capacity || limit < header) {
        return {};
      }
      const auto length = size - header;
      if (!length) {
        return {1, 0, 0, false};
      }
      const auto capacity = std::min(update_t::fragment, limit - header);
      if (length > update_t::fragments * capacity) {
        return {};
      }
      const auto count = (length + capacity - 1) / capacity;
      const auto stride = (length + count - 1) / count;
      return {count, stride, length, protect && count > 1};
    }

    /**
     * @brief Valid data bits for a selective request.
     *
     * @return A bit set for every data fragment, excluding parity.
     */
    unsigned mask() const {
      return (1u << count) - 1;
    }

    /**
     * @brief Unpadded data length, or full stride for the optional parity fragment.
     *
     * @param index Zero-based data or parity fragment index.
     * @return Number of payload bytes in this fragment.
     */
    unsigned bytes(unsigned index) const {
      return index == count - 1 ? length - stride * index : stride;
    }

    /**
     * @brief Charge a complete first send or only the requested retransmissions.
     *
     * @param missing Requested data fragment mask, or zero for the initial send.
     * @return Total bytes charged including transport overhead.
     */
    unsigned wire(unsigned missing = 0) const {
      if (!missing) {
        return length + count * (header + overhead) + (parity ? header + overhead + stride : 0);
      }
      unsigned total = 0;
      for (unsigned i = 0; i < count; ++i) {
        if (missing & (1u << i)) {
          total += header + overhead + bytes(i);
        }
      }
      return total;
    }

    /**
     * @brief Emit ordered fragments, with a separate authenticated XOR packet when requested.
     * @param update Complete logical body with its assigned serial and video reference.
     * @param missing Requested data mask, or zero for an initial transmission.
     * @param send Queue one complete, immutable control body synchronously.
     * @return False on the first failed enqueue. The client never presents partial drawings.
     */
    template<class Send>
    bool each(const update_t &update, unsigned missing, Send send) const {
      std::array<unsigned char, header + update_t::fragment> packet;
      auto *body = packet.data() + header;
      std::memcpy(packet.data(), update.data.data(), header);
      boost::endian::store_big_u16(packet.data() + 30, count);
      const auto emit = [&](unsigned index) {
        boost::endian::store_big_u16(packet.data() + 28, index);
        return send(std::string_view {reinterpret_cast<const char *>(packet.data()), header + bytes(index)});
      };
      std::array<unsigned char, update_t::fragment> check {};
      for (unsigned i = 0; i < count; ++i) {
        if (missing && !(missing & (1u << i))) {
          continue;
        }
        std::memcpy(body, update.data.data() + header + i * stride, bytes(i));
        if (parity && !missing) {
          for (unsigned j = 0; j < bytes(i); ++j) {
            check[j] ^= body[j];
          }
        }
        if (!emit(i)) {
          return false;
        }
      }
      if (parity && !missing) {
        std::memcpy(body, check.data(), stride);
        return emit(count);
      }
      return true;
    }
  };
}  // namespace stream
