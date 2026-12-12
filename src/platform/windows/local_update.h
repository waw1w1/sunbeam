/**
 * @file src/platform/windows/local_update.h
 * @brief Pack GPU-selected desktop pixels into one independently decodable Moonbeam update.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <span>
#include <vector>

// lib includes
#include <boost/endian/conversion.hpp>
#include <zlib.h>

// local includes
#include "src/video_idle.h"

namespace platf::dxgi {
  /** @brief Reusable scratch space for the few dirty tiles on an SDR desktop. */
  class local_update_encoder_t {
  public:
    using update_t = ::video::local_update_t;  ///< Payload shared with the video loop.

    /**
     * @brief Sort GPU slots, preserve every changed RGB value and reject oversized output.
     * @param update Destination. Sequence and base frame are filled by the session.
     * @param width Desktop width, equal to the negotiated video width.
     * @param height Desktop height, equal to the negotiated video height.
     * @param words Packed tile coordinates followed by little-endian RGBA words for each slot.
     * @return True for a complete overlay, including an explicit clear.
     */
    bool encode(update_t &update, unsigned width, unsigned height, std::span<const std::uint32_t> words) {
      update.size = 0;
      const auto count = words.size() / update_t::tile_words;
      if (count > update_t::max_tiles || words.size() % update_t::tile_words || !width || !height || width > UINT16_MAX || height > UINT16_MAX) {
        return false;
      }
      // Work groups finish in arbitrary order. Sorting the indices avoids moving entire tiles.
      std::array<unsigned, update_t::max_tiles> order;
      std::iota(order.begin(), order.begin() + count, 0);
      const auto key = [&](unsigned slot) {
        return words[slot * update_t::tile_words];
      };
      std::sort(order.begin(), order.begin() + count, [&](unsigned a, unsigned b) {
        return key(a) < key(b);
      });
      uncompressed.resize(words.size_bytes());
      for (std::size_t i = 0; i < count; ++i) {
        const auto pos = key(order[i]);
        const auto x = pos & 0xffff, y = pos >> 16;
        if (x >= width || y >= height || ((x | y) & 15) || (i && pos == key(order[i - 1]))) {
          return false;
        }
        auto *out = uncompressed.data() + i * update_t::tile_words * 4;
        boost::endian::store_big_u16(out, x);
        boost::endian::store_big_u16(out + 2, y);
        std::memcpy(out + 4, words.data() + order[i] * update_t::tile_words + 1, 16 * 16 * 4);
      }
      auto *data = update.data.data();
      uLongf length = 0;
      if (count) {
        length = update_t::capacity - update_t::header;
        if (compress2(data + update_t::header, &length, uncompressed.data(), static_cast<uLong>(uncompressed.size()), Z_BEST_SPEED) != Z_OK) {
          return false;
        }
      }
      boost::endian::store_big_u32(data, 1);
      boost::endian::store_big_u16(data + 12, width);
      boost::endian::store_big_u16(data + 14, height);
      boost::endian::store_big_u16(data + 16, static_cast<std::uint16_t>(count));
      boost::endian::store_big_u16(data + 18, 0);
      update.size = update_t::header + length;
      return true;
    }

  private:
    std::vector<unsigned char> uncompressed;  ///< At most 96 tiles, allocated on first change.
  };
}  // namespace platf::dxgi
