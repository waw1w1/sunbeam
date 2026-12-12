/**
 * @file src/platform/windows/adaptive_update.h
 * @brief Build bounded, lossless Moonbeam drawing commands from the entire comparison grid.
 */
#pragma once

// standard includes
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

// lib includes
#include <boost/endian/conversion.hpp>
#ifdef SUNSHINE_LIBDEFLATE
  #include <libdeflate.h>
#endif
#include <zlib.h>

// local includes
#include "src/video_idle.h"

namespace platf::dxgi {
  /** @brief Encoder-local rectangle merger and cache of previously submitted RGB snapshots. */
  class adaptive_update_encoder_t {
    using update_t = ::video::local_update_t;  ///< Logical payload, before MTU fragmentation.
    using word = std::uint32_t;  ///< Native RGBA word on Windows.
    static constexpr unsigned sparse = 256;  ///< Fast index path in adaptive_update_cs.hlsl.
    static constexpr unsigned grid_start = 5 + sparse;  ///< Header and optional dirty indices.

    /** @brief Non-overlapping rectangle in original desktop coordinates. */
    struct rect_t {
      unsigned x, y, w, h;  ///< Origin and dimensions after cropping.
      word color;  ///< Opaque solid RGBA or zero for a bitmap.
      unsigned offset = 0;  ///< Starting pixel in the snapshot's decoded bitmap array.

      /** @brief Extend adjacent solid runs or combine neighboring bitmap crops within one row. */
      bool append(const rect_t &other) {
        if (color != other.color) {
          return false;
        }
        if (color) {
          if (x + w != other.x || y != other.y || h != other.h) {
            return false;
          }
        } else {
          if ((x + w - 1) / 16 + 1 != other.x / 16) {
            return false;
          }
          const auto bottom = std::max(y + h, other.y + other.h);
          y = std::min(y, other.y);
          h = bottom - y;
        }
        w = other.x + other.w - x;
        return true;
      }

      /** @brief Extend into the next row without covering tiles assigned to other commands. */
      bool extend(const rect_t &other) {
        if (color != other.color) {
          return false;
        }
        if (color) {
          if (x != other.x || w != other.w || y + h != other.y) {
            return false;
          }
        } else {
          if (x / 16 != other.x / 16 || (x + w - 1) / 16 != (other.x + other.w - 1) / 16 || (y + h - 1) / 16 + 1 != other.y / 16) {
            return false;
          }
          const auto right = std::max(x + w, other.x + other.w);
          x = std::min(x, other.x);
          w = right - x;
        }
        h = other.y + other.h - y;
        return true;
      }
    };

    /** @brief Cached decoded values, never a chain of encoded dependencies. */
    struct snapshot_t {
      word serial = 0;  ///< Only valid when selected by an actual receiver acknowledgment.
      std::vector<rect_t> rects;  ///< In stable wire order, including fills.
      std::vector<word> pixels;  ///< Only non-solid regions consume this budget.
    };

  public:
    /** @brief One word of changed rows and columns per 256 by 256 pixels of encoder input. */
    static unsigned damage_words(unsigned width, unsigned height) {
      return ((width + 255) / 256) * ((height + 255) / 256);
    }

    /** @brief Size the typed GPU result for every visible group plus a bounded bitmap arena. */
    static unsigned words(unsigned width, unsigned height) {
      return grid_start + 2 * ((width + 15) / 16) * ((height + 15) / 16) + update_t::max_pixels + damage_words(width, height);
    }

    /**
     * @brief Serialize all changes from the immutable video base or leave normal video selected.
     * @param update Negotiated reference, body allowance and output.
     * @param width Visible desktop width in pixels.
     * @param height Visible desktop height in pixels.
     * @param gpu Mapped output of adaptive_update_cs.hlsl.
     * @return True when the exact snapshot has a valid representation within the byte allowance.
     */
    bool encode(update_t &update, unsigned width, unsigned height, std::span<const word> gpu) {
      update.size = 0;
      if (!width || !height || width > UINT16_MAX || height > UINT16_MAX || gpu.size() != words(width, height)) {
        return false;
      }
      auto &current = cache[update.serial % cache.size()];
      current.serial = 0;
      current.rects.clear();
      current.pixels.clear();
      if (update.refining && (!gpu[1] || gpu[3])) {
        // A full solid screen covers the reference completely. Never freeze an unfinished
        // video picture under a partial drawing, especially immediately after scrolling.
        return false;
      }
      if (gpu[1]) {
        if (!gpu[3]) {
          // The new screen is a single color, even if the old one contained matching islands.
          current.rects.push_back({0, 0, width, height, gpu[4]});
        } else if (gpu[2] > update_t::max_pixels || !collect(current, width, height, gpu)) {
          return false;
        }
      }
      const auto &source = cache[update.reference % cache.size()];
      const bool usable = update.mode == update_t::mode_e::extend && update.reference && source.serial == update.reference &&
                          update.serial - update.reference <= update_t::history;
      raw.clear();
      bool referenced = false;
      for (const auto &rect : current.rects) {
        referenced |= command(current, rect, usable ? &source : nullptr);
      }
      if (raw.size() > 65536) {
        return false;
      }
      auto *header = update.data.data();
      auto *body = header + update_t::adaptive_header;
      const auto budget = std::min(update.budget, update_t::packed_capacity);
      const auto length = static_cast<unsigned>(raw.size());
      auto packed = length > 32 ? compress_body(body, budget) : 0u;
      const bool compressed = packed && packed < length;
      if (!compressed) {
        if (length > budget) {
          return false;
        }
        packed = length;
        std::copy(raw.begin(), raw.end(), body);
      }
      boost::endian::store_big_u32(header, 2);
      boost::endian::store_big_u16(header + 12, width);
      boost::endian::store_big_u16(header + 14, height);
      boost::endian::store_big_u16(header + 16, static_cast<std::uint16_t>(current.rects.size()));
      boost::endian::store_big_u16(header + 18, compressed);
      boost::endian::store_big_u32(header + 20, referenced ? update.reference : 0);
      boost::endian::store_big_u16(header + 24, length ? length - 1 : 0);
      boost::endian::store_big_u16(header + 26, static_cast<std::uint16_t>(packed));
      current.serial = update.serial;
      update.size = update_t::adaptive_header + packed;
      return true;
    }

  private:
    /** @brief Use a reusable compressor when available. Both paths emit the same Android zlib format. */
    unsigned compress_body(unsigned char *body, unsigned budget) {
#ifdef SUNSHINE_LIBDEFLATE
      if (!compressor) {
        compressor.reset(libdeflate_alloc_compressor(4));
      }
      if (compressor) {
        return static_cast<unsigned>(libdeflate_zlib_compress(compressor.get(), raw.data(), raw.size(), body, budget));
      }
#endif
      uLongf length = budget;
      return compress2(body, &length, raw.data(), static_cast<uLong>(raw.size()), Z_BEST_SPEED) == Z_OK ? static_cast<unsigned>(length) : 0;
    }

    /** @brief Read one crop record from the shader's two-word dense grid. */
    static rect_t crop(const word *grid, unsigned tile, unsigned columns) {
      const auto edges = grid[2 * tile];
      const auto value = grid[2 * tile + 1];
      return {16 * (tile % columns) + (edges & 15), 16 * (tile / columns) + ((edges >> 4) & 15), ((edges >> 8) & 15) + 1, ((edges >> 12) & 15) + 1, value > update_t::max_pixels ? value : 0, value - 1};
    }

    /** @brief Merge on exact edges, then gather bitmap runs only after their bounds are known. */
    bool collect(snapshot_t &image, unsigned width, unsigned height, std::span<const word> gpu) {
      const auto columns = (width + 15) / 16;
      const auto cells = columns * ((height + 15) / 16);
      const auto *grid = gpu.data() + grid_start;
      const auto *pixels = grid + 2 * cells;
      const auto count = gpu[1];
      if (count > cells) {
        return false;
      }
      if (count <= sparse) {
        std::copy_n(gpu.data() + 5, count, indices.begin());
        std::sort(indices.begin(), indices.begin() + count);
        if (indices[count - 1] >= cells) {
          return false;
        }
      }
      previous.assign(columns, 0);
      auto finish = [&](const rect_t &run) {
        auto &above = previous[run.x / 16];
        if (above && image.rects[above - 1].extend(run)) {
          return true;
        }
        if (image.rects.size() >= update_t::max_rects) {
          return false;
        }
        image.rects.push_back(run);
        above = static_cast<unsigned>(image.rects.size());
        return true;
      };
      rect_t run {};
      for (unsigned i = 0; i < (count <= sparse ? count : cells); ++i) {
        const auto tile = count <= sparse ? indices[i] : i;
        if (!grid[2 * tile + 1]) {
          continue;
        }
        const auto r = crop(grid, tile, columns);
        if (run.w) {
          if (run.y / 16 == r.y / 16 && run.append(r)) {
            continue;
          }
          if (!finish(run)) {
            return false;
          }
        }
        run = r;
      }
      if (!run.w || !finish(run)) {
        return false;
      }
      merge_shapes(image.rects);
      for (auto &rect : image.rects) {
        if (rect.color) {
          continue;
        }
        rect.offset = static_cast<unsigned>(image.pixels.size());
        if (rect.w * rect.h > update_t::max_pixels - rect.offset) {
          return false;
        }
        image.pixels.resize(rect.offset + rect.w * rect.h);
        for (auto row = rect.y / 16; row <= (rect.y + rect.h - 1) / 16; ++row) {
          for (auto col = rect.x / 16; col <= (rect.x + rect.w - 1) / 16; ++col) {
            const auto tile = row * columns + col;
            if (!grid[2 * tile + 1]) {
              continue;
            }
            const auto r = crop(grid, tile, columns);
            if (r.x >= rect.x + rect.w || r.y >= rect.y + rect.h || r.x + r.w <= rect.x || r.y + r.h <= rect.y) {
              continue;
            }
            if ((!r.color && (r.offset >= gpu[2] || r.w * r.h > gpu[2] - r.offset)) || r.x < rect.x || r.y < rect.y || r.x + r.w > rect.x + rect.w || r.y + r.h > rect.y + rect.h) {
              return false;
            }
            for (unsigned y = 0; y < r.h; ++y) {
              auto *out = image.pixels.data() + rect.offset + (r.y - rect.y + y) * rect.w + (r.x - rect.x);
              if (r.color) {
                std::fill_n(out, r.w, r.color);
              } else {
                std::copy_n(pixels + r.offset + y * r.w, r.w, out);
              }
            }
          }
        }
      }
      return true;
    }

    /** @brief Keep a small moving shape independent of the tile boundaries it happens to cross. */
    static void merge_shapes(std::vector<rect_t> &rects) {
      // Bound the neighborhood search. Dense text already has stable row runs.
      if (rects.size() < 2 || rects.size() > 32) {
        return;
      }
      unsigned pixels = 0;
      for (const auto &r : rects) {
        pixels += r.color ? 0 : r.w * r.h;
      }
      for (std::size_t i = 0; i < rects.size(); ++i) {
        if (rects[i].color) {
          continue;
        }
        auto box = rects[i];
        auto cost = pixels - box.w * box.h;
        auto members = 1u << i;
        unsigned before;
        do {
          before = members;
          for (std::size_t j = 0; j < rects.size(); ++j) {
            const auto &r = rects[j];
            if ((members & (1u << j)) || r.x > box.x + box.w + 2 || r.y > box.y + box.h + 2 || box.x > r.x + r.w + 2 || box.y > r.y + r.h + 2) {
              continue;
            }
            const auto right = std::max(box.x + box.w, r.x + r.w);
            const auto bottom = std::max(box.y + box.h, r.y + r.h);
            box.x = std::min(box.x, r.x);
            box.y = std::min(box.y, r.y);
            box.w = right - box.x;
            box.h = bottom - box.y;
            cost -= r.color ? 0 : r.w * r.h;
            members |= 1u << j;
          }
        } while (members != before && box.w * box.h <= 4096);
        const auto area = box.w * box.h;
        if (members == (1u << i) || area > 4096 || cost + area > update_t::max_pixels) {
          continue;
        }
        pixels = cost + area;
        rects[i] = box;
        for (std::size_t j = rects.size(); j-- > 0;) {
          if (members & (1u << j) && j != i) {
            rects.erase(rects.begin() + j);
            if (j < i) {
              --i;
            }
          }
        }
      }
    }

    /** @brief Emit a fill, literal RGBA, translated exact copy or bytewise delta from a confirmed drawing. */
    bool command(const snapshot_t &image, const rect_t &r, const snapshot_t *source) {
      const auto start = raw.size();
      raw.resize(start + 9);
      auto *out = raw.data() + start;
      boost::endian::store_big_u16(out, r.x);
      boost::endian::store_big_u16(out + 2, r.y);
      boost::endian::store_big_u16(out + 4, r.w);
      boost::endian::store_big_u16(out + 6, r.h);
      if (r.color) {
        out[8] = 1;
        raw.push_back(static_cast<unsigned char>(r.color));
        raw.push_back(static_cast<unsigned char>(r.color >> 8));
        raw.push_back(static_cast<unsigned char>(r.color >> 16));
        return false;
      }
      const auto *bytes = reinterpret_cast<const unsigned char *>(image.pixels.data() + r.offset);
      const auto length = r.w * r.h * sizeof(word);
      unsigned index = 0;
      const unsigned char *delta = nullptr;
      if (source) {
        for (unsigned i = 0; i < source->rects.size(); ++i) {
          const auto &prev = source->rects[i];
          if (prev.color || prev.w != r.w || prev.h != r.h) {
            continue;
          }
          const auto *old = reinterpret_cast<const unsigned char *>(source->pixels.data() + prev.offset);
          if (!std::memcmp(bytes, old, length)) {
            out[8] = 3;
            raw.push_back(static_cast<unsigned char>(i >> 8));
            raw.push_back(static_cast<unsigned char>(i));
            return true;
          }
          if (prev.x == r.x && prev.y == r.y && length >= 64) {
            // Sample the same position, favoring a difference only when it creates more zeros.
            int savings = 0;
            for (std::size_t j = 0; j < length; j += std::max<std::size_t>(1, length / 128) | 1) {
              savings += (old[j] == bytes[j]) - (bytes[j] == 0);
            }
            if (savings > 0) {
              delta = old;
              index = i;
            }
          }
        }
      }
      out[8] = delta ? 4 : 2;
      if (delta) {
        raw.push_back(static_cast<unsigned char>(index >> 8));
        raw.push_back(static_cast<unsigned char>(index));
        const auto offset = raw.size();
        raw.resize(offset + length);
        for (std::size_t i = 0; i < length; ++i) {
          raw[offset + i] = static_cast<unsigned char>(bytes[i] - delta[i]);
        }
      } else {
        raw.insert(raw.end(), bytes, bytes + length);
      }
      return delta != nullptr;
    }

    std::array<snapshot_t, update_t::history + 1> cache;  ///< Confirmed references and one candidate slot.
    std::array<unsigned, sparse> indices;  ///< Sparse tile indices in screen order.
    std::vector<unsigned> previous;  ///< One-based index of the last run in each starting column.
    std::vector<unsigned char> raw;  ///< Reusable command stream before optional deflate.
#ifdef SUNSHINE_LIBDEFLATE
    std::unique_ptr<libdeflate_compressor, decltype(&libdeflate_free_compressor)> compressor {nullptr, libdeflate_free_compressor};  ///< Active encoder scratch.
#endif
  };
}  // namespace platf::dxgi
