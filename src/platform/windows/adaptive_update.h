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
    static constexpr unsigned max_side = 2048;  ///< Longest side of a v3 source texture.
    static constexpr unsigned same_x = 1, same_y = 2, copy_x = 4, copy_y = 8;  ///< Pixel proofs from pattern_update_cs.

    /** @brief Non-overlapping rectangle in original desktop coordinates. */
    struct rect_t {
      unsigned x, y, w, h;  ///< Origin and dimensions after cropping.
      word color;  ///< Opaque solid RGBA or zero for a bitmap.
      unsigned offset = 0;  ///< Starting pixel in the snapshot's decoded bitmap array.
      unsigned px = 0, py = 0;  ///< Period per axis, zero for a literal axis.
      unsigned matches = 0;  ///< All constituent tiles match their left or upper neighbor.

      /** @brief Number of columns in the smallest verified source. */
      unsigned columns() const {
        return px ? std::min(w, px) : w;
      }

      /** @brief Number of rows in the smallest verified source. */
      unsigned rows() const {
        return py ? std::min(h, py) : h;
      }

      /** @brief A repeated texture is never a literal bitmap reference. */
      bool pattern() const {
        return columns() < w || rows() < h;
      }

      /** @brief Extend adjacent solid runs or combine neighboring bitmap crops within one row. */
      bool append(const rect_t &other) {
        if (color != other.color || px != other.px || py != other.py) {
          return false;
        }
        if (px || py) {
          if (y != other.y || h != other.h || x + w != other.x || (px ? !(other.matches & copy_x) : w + other.w > max_side)) {
            return false;
          }
          matches &= other.matches;
        } else if (color) {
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
        if (color != other.color || px != other.px || py != other.py) {
          return false;
        }
        if (px || py) {
          if (x != other.x || w != other.w || y + h != other.y || (py ? !(other.matches & copy_y) : h + other.h > max_side)) {
            return false;
          }
        } else if (color) {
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
      update_t::color_e color = update_t::color_e::legacy;  ///< References never cross a transfer-function change.
      word background = 0;  ///< Original drawing serial, never a chain of intermediate states.
      std::vector<rect_t> rects;  ///< In stable wire order, including fills.
      std::vector<word> pixels;  ///< Only non-solid regions consume this budget.
    };

  public:
    /**
     * @brief Check whether an acknowledged drawing retains the same flat background.
     *
     * @param serial Acknowledged drawing identifier.
     * @param background Candidate background identifier.
     * @return True if the cached drawing is or directly uses this background.
     */
    bool shares_background(word serial, word background) const {
      const auto &image = cache[serial % cache.size()];
      return serial && image.serial == serial && (serial == background ? image.background == 0 : image.background == background);
    }

    /**
     * @brief One word of changed rows and columns per 256 by 256 pixels of encoder input.
     *
     * @param width Input width in pixels.
     * @param height Input height in pixels.
     * @return Number of 32-bit damage masks.
     */
    static unsigned damage_words(unsigned width, unsigned height) {
      return ((width + 255) / 256) * ((height + 255) / 256);
    }

    /**
     * @brief Size the typed GPU result for every visible group plus a bounded bitmap arena.
     *
     * @param width Input width in pixels.
     * @param height Input height in pixels.
     * @return Number of 32-bit words required for the complete readback.
     */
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
      update.pattern_count = 0;
      update.changed_pixels = 0;
      if (!width || !height || width > UINT16_MAX || height > UINT16_MAX || gpu.size() != words(width, height)) {
        return false;
      }
      auto &current = cache[update.serial % cache.size()];
      current.serial = 0;
      current.color = update.color;
      current.rects.clear();
      current.pixels.clear();
      const bool solid = !(gpu[3] & 1);
      update.bitmap_pixels = solid ? 0 : gpu[2];
      update.changed_pixels = update.patterns ? gpu[3] >> 1 : 0;
      const bool opaque = update.changed_pixels == width * height;
      // Only a completely opaque drawing can cover an unfinished video base
      // indefinitely. A single intervening edit always has a video successor.
      update.interleaved &= update.refining && !solid && !opaque;
      if (update.refining && (!gpu[1] || (!solid && !opaque && (!update.interleaved || !update.changed_pixels || update.changed_pixels > width * height / 1024 || gpu[1] > sparse)))) {
        return false;
      }
      if (gpu[1]) {
        if (solid) {
          // The new screen is a single color, even if the old one contained matching islands.
          current.rects.push_back({0, 0, width, height, gpu[4]});
        } else if (update.bitmap_pixels > update_t::max_pixels || !collect(current, width, height, gpu, update.patterns)) {
          return false;
        }
      }
      const auto &source = cache[update.reference % cache.size()];
      const bool usable = update.mode == update_t::mode_e::extend && update.reference && source.serial == update.reference && source.color == update.color &&
                          update.serial - update.reference <= update_t::history;
      if (update.background && (!update.patterns || !usable || !shares_background(update.reference, update.background))) {
        return false;
      }
      raw.clear();
      bool referenced = update.background != 0;
      for (const auto &rect : current.rects) {
        if (rect.pattern() && ++update.pattern_count > 32) {
          return false;
        }
        referenced |= command(current, rect, usable ? &source : nullptr);
      }
      if (raw.size() > 65536) {
        return false;
      }
      auto *header = update.data.data();
      auto *body = header + update_t::adaptive_header;
      const auto budget = std::min(update.budget, update_t::packed_capacity);
      const auto length = static_cast<unsigned>(raw.size());
      auto packed = length > 32 ? compress_body(body, budget, update.interleaved) : 0u;
      const bool compressed = packed && packed < length;
      if (!compressed) {
        if (length > budget) {
          return false;
        }
        packed = length;
        std::copy(raw.begin(), raw.end(), body);
      }
      const bool hdr = update.color == update_t::color_e::hdr;
      const auto legacy_version = update.patterns ? 3 : 2;
      boost::endian::store_big_u32(header, update.color == update_t::color_e::legacy ? legacy_version : 4);
      boost::endian::store_big_u16(header + 12, width);
      boost::endian::store_big_u16(header + 14, height);
      boost::endian::store_big_u16(header + 16, static_cast<std::uint16_t>(current.rects.size()));
      boost::endian::store_big_u16(header + 18, (hdr ? update_t::hdr_flag : 0) | (update.background ? 2 : 0) | unsigned(compressed));
      boost::endian::store_big_u32(header + 20, referenced ? update.reference : 0);
      boost::endian::store_big_u16(header + 24, length ? length - 1 : 0);
      boost::endian::store_big_u16(header + 26, static_cast<std::uint16_t>(packed));
      current.serial = update.serial;
      current.background = update.background;
      update.size = update_t::adaptive_header + packed;
      return true;
    }

  private:
    /**
     * @brief Compress a bounded drawing without changing the Android zlib format.
     * @param body Destination after the update header.
     * @param budget Maximum compressed bytes available.
     * @param single Whether the drawing must fit a single fragment between video pictures.
     * @return Compressed bytes or zero on failure.
     */
    unsigned compress_body(unsigned char *body, unsigned budget, [[maybe_unused]] bool single) {
#ifdef SUNSHINE_LIBDEFLATE
      if (!compressor) {
        compressor.reset(libdeflate_alloc_compressor(4));
      }
      if (compressor) {
        const auto size = libdeflate_zlib_compress(compressor.get(), raw.data(), raw.size(), body, budget);
        // Retry only small near misses. Already fitting packets and large
        // continuous drawings keep the original bytes and compression cost.
        if (single && size > update_t::fragment && size <= update_t::fragment * 9 / 8 && raw.size() > update_t::fragment && raw.size() <= 4096) {
          if (!compact) {
            compact.reset(libdeflate_alloc_compressor(7));
          }
          if (compact) {
            return static_cast<unsigned>(libdeflate_zlib_compress(compact.get(), raw.data(), raw.size(), body, budget));
          }
        }
        return static_cast<unsigned>(size);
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

    /** @brief Resolve verified neighboring tiles in screen order, preserving transparent margins. */
    bool resolve(rect_t &r, const word *grid, unsigned tile, unsigned columns, unsigned cells, unsigned width, unsigned height, unsigned count) {
      const auto flags = grid[2 * tile] >> 16;
      if (((flags & copy_x) && tile % columns == 0) || ((flags & copy_y) && tile < columns)) {
        return false;
      }
      if (flags & copy_x) {
        offsets[tile] = offsets[tile - 1];
      } else if (flags & copy_y) {
        offsets[tile] = offsets[tile - columns];
      } else {
        offsets[tile] = r.offset;
      }
      // Small drawings still use the ordinary compact atlas and its reference cache.
      if (count <= update_t::max_pixels / 256) {
        return true;
      }
      const bool across = (flags & copy_x) || (tile % columns + 1 < columns && (grid[2 * (tile + 1)] >> 16 & copy_x));
      const bool down = (flags & copy_y) || (tile + columns < cells && (grid[2 * (tile + columns)] >> 16 & copy_y));
      if (r.color && !(across && r.w < 16) && !(down && r.h < 16)) {
        return true;
      }
      // A row of separated dots has a period of sixteen, including the empty
      // space. Only expand into the same cell, which owns those transparent pixels.
      const auto period = [](unsigned &position, unsigned &size, unsigned limit, bool uniform, bool repeated) {
        if (repeated && size < 16) {
          position &= ~15u;
          size = std::min(16u, limit - position);
          return 16u;
        }
        return uniform ? 1u : repeated ? 16u :
                                         0u;
      };
      r.px = period(r.x, r.w, width, flags & same_x, across);
      r.py = period(r.y, r.h, height, flags & same_y, down);
      r.matches = flags;
      r.color = 0;
      return true;
    }

    /** @brief Merge on exact edges, then gather bitmap runs only after their bounds are known. */
    bool collect(snapshot_t &image, unsigned width, unsigned height, std::span<const word> gpu, bool patterns) {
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
      if (patterns) {
        offsets.resize(cells);
      }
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
        auto r = crop(grid, tile, columns);
        if (patterns && !resolve(r, grid, tile, columns, cells, width, height, count)) {
          return false;
        }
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
      if (std::none_of(image.rects.begin(), image.rects.end(), [](const rect_t &r) {
            return r.px || r.py;
          })) {
        merge_shapes(image.rects);
      }
      for (auto &rect : image.rects) {
        if (rect.color) {
          continue;
        }
        rect.offset = static_cast<unsigned>(image.pixels.size());
        const auto stride = rect.columns();
        const auto lines = rect.rows();
        if (stride * lines > update_t::max_pixels - rect.offset) {
          return false;
        }
        image.pixels.resize(rect.offset + stride * lines);
        for (auto row = rect.y / 16; row <= (rect.y + lines - 1) / 16; ++row) {
          for (auto col = rect.x / 16; col <= (rect.x + stride - 1) / 16; ++col) {
            const auto tile = row * columns + col;
            if (!grid[2 * tile + 1]) {
              continue;
            }
            const auto r = crop(grid, tile, columns);
            if (r.x >= rect.x + stride || r.y >= rect.y + lines || r.x + r.w <= rect.x || r.y + r.h <= rect.y) {
              continue;
            }
            const auto flags = patterns ? grid[2 * tile] >> 16 : 0;
            const auto pitch = flags & same_x ? 1 : r.w;
            const auto source_size = pitch * (flags & same_y ? 1 : r.h);
            const auto source = patterns ? offsets[tile] : r.offset;
            if ((!r.color && (source >= gpu[2] || source_size > gpu[2] - source)) || r.x < rect.x || r.y < rect.y || r.x + r.w > rect.x + rect.w || r.y + r.h > rect.y + rect.h) {
              return false;
            }
            const auto length = std::min(r.w, rect.x + stride - r.x);
            const auto rows = std::min(r.h, rect.y + lines - r.y);
            for (unsigned y = 0; y < rows; ++y) {
              auto *out = image.pixels.data() + rect.offset + (r.y - rect.y + y) * stride + (r.x - rect.x);
              if (r.color) {
                std::fill_n(out, length, r.color);
              } else if (flags & same_x) {
                std::fill_n(out, length, pixels[source + (flags & same_y ? 0 : y)]);
              } else {
                std::copy_n(pixels + source + (flags & same_y ? 0 : y * pitch), length, out);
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

    /** @brief Emit a fill, repeated or literal RGBA, exact copy or difference from a confirmed drawing. */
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
        if (image.color == update_t::color_e::hdr) {
          raw.push_back(static_cast<unsigned char>(r.color >> 24));
        }
        return false;
      }
      const auto *bytes = reinterpret_cast<const unsigned char *>(image.pixels.data() + r.offset);
      const auto length = r.columns() * r.rows() * sizeof(word);
      const bool pattern = r.pattern();
      unsigned index = 0;
      const unsigned char *delta = nullptr;
      if (source) {
        unsigned best = 0;
        for (unsigned i = 0; i < source->rects.size(); ++i) {
          const auto &prev = source->rects[i];
          if (prev.color || prev.pattern() != pattern) {
            continue;
          }
          const auto *old = reinterpret_cast<const unsigned char *>(source->pixels.data() + prev.offset);
          const bool same_shape = prev.columns() == r.columns() && prev.rows() == r.rows();
          if (same_shape && !std::memcmp(bytes, old, length)) {
            out[8] = pattern ? 6 : 3;
            raw.push_back(static_cast<unsigned char>(i >> 8));
            raw.push_back(static_cast<unsigned char>(i));
            return true;
          }
          if (length < 64) {
            continue;
          }
          if (pattern) {
            // A moving edge can split a stationary background into different rectangles.
            // Choose the old one covering the most source texels, then predict just once.
            const auto left = std::max(prev.x, r.x), right = std::min(prev.x + prev.w, r.x + r.columns());
            const auto top = std::max(prev.y, r.y), bottom = std::min(prev.y + prev.h, r.y + r.rows());
            if (right > left && bottom > top && (right - left) * (bottom - top) > best) {
              best = (right - left) * (bottom - top);
              index = i;
            }
          } else if (same_shape && prev.x == r.x && prev.y == r.y) {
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
        if (best * 2 > r.columns() * r.rows()) {
          const auto &prev = source->rects[index];
          const auto *old = source->pixels.data() + prev.offset;
          prediction.resize(r.columns() * r.rows());
          unsigned equal = 0;
          for (unsigned y = 0; y < r.rows(); ++y) {
            const auto sy = r.y + y - prev.y;
            for (unsigned x = 0; x < r.columns(); ++x) {
              const auto sx = r.x + x - prev.x;
              const auto pos = y * r.columns() + x;
              const auto value = sx < prev.w && sy < prev.h ? old[(sy % prev.rows()) * prev.columns() + sx % prev.columns()] : 0;
              prediction[pos] = value;
              equal += value && value == image.pixels[r.offset + pos];
            }
          }
          if (equal * 2 > prediction.size()) {
            delta = reinterpret_cast<const unsigned char *>(prediction.data());
          }
        }
      }
      out[8] = (pattern ? 5 : 2) + (delta ? 2 : 0);
      if (delta) {
        raw.push_back(static_cast<unsigned char>(index >> 8));
        raw.push_back(static_cast<unsigned char>(index));
      }
      if (pattern) {
        const auto offset = raw.size();
        raw.resize(offset + 4);
        boost::endian::store_big_u16(raw.data() + offset, r.columns());
        boost::endian::store_big_u16(raw.data() + offset + 2, r.rows());
      }
      if (delta) {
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
    std::vector<unsigned> offsets;  ///< Resolved literal location of each v3 bitmap tile.
    std::vector<word> prediction;  ///< Previous pattern sampled at the new source coordinates.
    std::vector<unsigned char> raw;  ///< Reusable command stream before optional deflate.
#ifdef SUNSHINE_LIBDEFLATE
    std::unique_ptr<libdeflate_compressor, decltype(&libdeflate_free_compressor)> compressor {nullptr, libdeflate_free_compressor};  ///< Active encoder scratch.
    decltype(compressor) compact {nullptr, libdeflate_free_compressor};  ///< Lazily allocated for one bounded retry.
#endif
  };
}  // namespace platf::dxgi
