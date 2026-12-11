/**
 * @file src/platform/mic_output_unsupported.cpp
 * @brief Virtual microphone stub for platforms without a host-side implementation yet.
 */
#include "src/logging.h"
#include "src/platform/mic_output.h"

namespace platf {
  std::unique_ptr<mic_output_t> open_mic_output(std::uint32_t, int) {
    BOOST_LOG(warning) << "Client microphones are not supported on this host platform yet";
    return nullptr;
  }
}  // namespace platf
