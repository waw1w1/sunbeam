/**
 * @file file_handler.cpp
 * @brief Definitions for file handling functions.
 */

// standard includes
#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>

// local includes
#include "file_handler.h"
#include "logging.h"

namespace file_handler {
  log_chunk_t read_log(const char *path, std::string_view cursor) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const std::streamoff end = file.tellg();
    if (end <= 0) {
      return {};
    }
    // A restarted service can already have written more bytes than the previous log.
    // Check both the beginning and the cursor boundary without scanning the whole file.
    auto token = [&](std::streamoff pos) {
      std::array<char, 256> bytes {};
      const auto n = std::min<std::streamoff>(128, pos);
      file.seekg(0).read(bytes.data(), n);
      file.seekg(pos - n).read(bytes.data() + n, n);
      return std::format("{}-{}", pos, std::hash<std::string_view> {}({bytes.data(), size_t(n * 2)}));
    };
    std::streamoff start = 0;
    if (!cursor.empty()) {
      const auto [ptr, ec] = std::from_chars(cursor.data(), cursor.data() + cursor.size(), start);
      if (ec != std::errc {} || start <= 0 || start > end || token(start) != cursor) {
        start = 0;
      }
    }
    log_chunk_t chunk;
    chunk.append = start != 0;
    chunk.text.resize_and_overwrite(end - start, [&](char *data, size_t size) {
      file.seekg(start).read(data, size);
      return file.gcount();
    });
    if (!file) {
      return {};
    }
    const auto newline = chunk.text.rfind('\n');
    chunk.cursor = newline == std::string::npos ? (chunk.append ? cursor : "") : token(start + newline + 1);
    return chunk;
  }

  std::string get_parent_directory(const std::string &path) {
    // remove any trailing path separators
    std::string trimmed_path = path;
    while (!trimmed_path.empty() && trimmed_path.back() == '/') {
      trimmed_path.pop_back();
    }

    std::filesystem::path p(trimmed_path);
    return p.parent_path().string();
  }

  bool make_directory(const std::string &path) {
    // first, check if the directory already exists
    if (std::filesystem::exists(path)) {
      return true;
    }

    return std::filesystem::create_directories(path);
  }

  std::string read_file(const char *path) {
    if (!std::filesystem::exists(path)) {
      BOOST_LOG(debug) << "Missing file: " << path;
      return {};
    }

    std::ifstream in(path);
    return std::string {(std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()};
  }

  int write_file(const char *path, const std::string_view &contents) {
    std::ofstream out(path);

    if (!out.is_open()) {
      return -1;
    }

    out << contents;

    return 0;
  }
}  // namespace file_handler
