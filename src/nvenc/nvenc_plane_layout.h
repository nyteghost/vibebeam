/**
 * @file src/nvenc/nvenc_plane_layout.h
 * @brief Plane offset and size arithmetic for NVENC CUDA input buffers.
 */
#pragma once

// standard includes
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// lib includes
#include <ffnvcodec/nvEncodeAPI.h>

namespace nvenc {

  /**
   * @brief One plane inside an NVENC input buffer.
   */
  struct plane_t {
    std::size_t offset;  ///< Byte offset of the plane from the buffer start.
    std::size_t width_bytes;  ///< Bytes copied per row.
    std::uint32_t rows;  ///< Number of rows in the plane.
  };

  /**
   * @brief Layout of all planes of an NVENC input buffer.
   */
  struct plane_layout_t {
    int count;  ///< Number of valid entries in `planes`.
    std::array<plane_t, 3> planes;  ///< Planes in Y, U, V (or Y, UV) order.
    std::uint32_t allocation_rows;  ///< Total rows to allocate at the buffer pitch.
  };

  /**
   * @brief Compute the plane layout of an NVENC input buffer.
   * @param format NVENC buffer format. NV12, YUV420_10BIT, YUV444 and YUV444_10BIT are supported.
   * @param width Frame width in pixels.
   * @param height Frame height in pixels.
   * @param pitch Row pitch in bytes, shared by all planes.
   * @return The layout, or `std::nullopt` for an unsupported format.
   */
  constexpr std::optional<plane_layout_t> plane_layout(NV_ENC_BUFFER_FORMAT format, std::uint32_t width, std::uint32_t height, std::size_t pitch) {
    std::size_t bytes_per_sample;
    bool planar_444;
    switch (format) {
      case NV_ENC_BUFFER_FORMAT_NV12:
        bytes_per_sample = 1;
        planar_444 = false;
        break;
      case NV_ENC_BUFFER_FORMAT_YUV420_10BIT:
        bytes_per_sample = 2;
        planar_444 = false;
        break;
      case NV_ENC_BUFFER_FORMAT_YUV444:
        bytes_per_sample = 1;
        planar_444 = true;
        break;
      case NV_ENC_BUFFER_FORMAT_YUV444_10BIT:
        bytes_per_sample = 2;
        planar_444 = true;
        break;
      default:
        return std::nullopt;
    }

    const std::size_t width_bytes = width * bytes_per_sample;
    const std::size_t plane_bytes = pitch * height;

    if (planar_444) {
      return plane_layout_t {
        3,
        {{{0, width_bytes, height}, {plane_bytes, width_bytes, height}, {2 * plane_bytes, width_bytes, height}}},
        3 * height,
      };
    }

    // Interleaved UV at half width has the same byte width as luma.
    return plane_layout_t {
      2,
      {{{0, width_bytes, height}, {plane_bytes, width_bytes, height / 2}, {0, 0, 0}}},
      height + height / 2,
    };
  }

}  // namespace nvenc
