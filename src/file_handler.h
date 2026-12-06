/**
 * @file file_handler.h
 * @brief Declarations for file handling functions.
 */
#pragma once

// standard includes
#include <string>
#include <string_view>

/**
 * @brief Responsible for file handling functions.
 */
namespace file_handler {
  /** @brief Snapshot of a log or the suffix after a validated byte cursor. */
  struct log_chunk_t {
    std::string text;  ///< Raw bytes, including any incomplete final record.
    std::string cursor;  ///< Resume at the first byte after the last complete line.
    bool append = false;  ///< Replace only the previous incomplete line when true.
  };

  /**
   * @brief Read an append-only log, restarting after rotation or truncation.
   * @param path Current log filename.
   * @param cursor Opaque offset and boundary fingerprint from the previous response.
   * @return Log snapshot or delta. A missing log clears the previous snapshot.
   */
  log_chunk_t read_log(const char *path, std::string_view cursor);

  /**
   * @brief Get the parent directory of a file or directory.
   * @param path The path of the file or directory.
   * @return The parent directory.
   * @examples
   * std::string parent_dir = get_parent_directory("path/to/file");
   * @examples_end
   */
  std::string get_parent_directory(const std::string &path);

  /**
   * @brief Make a directory.
   * @param path The path of the directory.
   * @return `true` on success, `false` on failure.
   * @examples
   * bool dir_created = make_directory("path/to/directory");
   * @examples_end
   */
  bool make_directory(const std::string &path);

  /**
   * @brief Read a file to string.
   * @param path The path of the file.
   * @return The contents of the file.
   * @examples
   * std::string contents = read_file("path/to/file");
   * @examples_end
   */
  std::string read_file(const char *path);

  /**
   * @brief Writes a file.
   * @param path The path of the file.
   * @param contents The contents to write.
   * @return ``0`` on success, ``-1`` on failure.
   * @examples
   * int write_status = write_file("path/to/file", "file contents");
   * @examples_end
   */
  int write_file(const char *path, const std::string_view &contents);
}  // namespace file_handler
