/**
 * @file src/platform/mic_output.h
 * @brief Virtual microphone that plays client microphone audio into the host.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace platf {
  /**
   * @brief A host-side virtual microphone fed with 16-bit PCM.
   *
   * Host applications record from it like any other microphone. Implementations
   * create the device on open and remove it again when destroyed.
   */
  class mic_output_t {
  public:
    virtual ~mic_output_t() = default;

    /**
     * @brief Play interleaved signed 16-bit samples.
     * @return 0 on success, -1 when the device failed and must be reopened.
     */
    virtual int write(const std::int16_t *samples, std::size_t frame_count) = 0;
  };

  /**
   * @brief Create the virtual microphone.
   * @param sample_rate Sample rate of the PCM passed to write().
   * @param channels Channel count of the PCM passed to write().
   * @return The device, or nullptr when the platform cannot provide one.
   */
  std::unique_ptr<mic_output_t> open_mic_output(std::uint32_t sample_rate, int channels);
}  // namespace platf
