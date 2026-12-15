/**
 * @file src/logging_sources.cpp
 * @brief Log sources shared by the host and standalone Windows device tools.
 *
 * The tools report UTF conversion errors without initializing the host's
 * FFmpeg, display-device or file logging backends.
 */
// lib includes
#include <boost/log/sources/severity_logger.hpp>

// local includes
#include "logging.h"

namespace bl = boost::log;

bl::sources::severity_logger<int> verbose {0};  ///< Dominating output.
bl::sources::severity_logger<int> debug {1};  ///< Follow what is happening.
bl::sources::severity_logger<int> info {2};  ///< Should be informed about.
bl::sources::severity_logger<int> warning {3};  ///< Strange events.
bl::sources::severity_logger<int> error {4};  ///< Recoverable errors.
bl::sources::severity_logger<int> fatal {5};  ///< Unrecoverable errors.
#ifdef SUNSHINE_TESTS
bl::sources::severity_logger<int> tests {10};  ///< Automatic tests output.
#endif
