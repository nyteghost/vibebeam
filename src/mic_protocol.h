/**
 * @file src/mic_protocol.h
 * @brief Wire format of the Foundation-compatible client microphone stream.
 *
 * Each UDP datagram carries a 12-byte header (flags, packet type 0x61, sequence
 * number, millisecond timestamp, SSRC; multi-byte fields little-endian) and one
 * 20 ms, 48 kHz mono Opus frame. When SS_ENC_MIC is negotiated the frame is
 * AES-128-CBC encrypted with PKCS#7 padding, using the launch session's
 * remote-input key. The IV's first four bytes are the big-endian sum of the
 * session key ID and the packet's sequence number; the remaining bytes are zero.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "crypto.h"

namespace mic_redirect {
  /// Encryption flag for the microphone stream in x-ss-general.encryption*.
  constexpr std::uint32_t SS_ENC_MIC = 0x08;

  /// Port offset of the microphone stream (48001 with the default base port).
  constexpr int MIC_STREAM_PORT = 12;

  /// Packet type of an Opus microphone datagram.
  constexpr std::uint8_t PACKET_TYPE_OPUS = 0x61;

  /// SSRC the current clients put in every microphone datagram.
  constexpr std::uint32_t PACKET_MAGIC = 0x12345678;

  /// Largest datagram a client sends (MAX_MIC_PACKET_SIZE in moonlight-common-c).
  constexpr std::size_t MAX_PACKET_SIZE = 1400;

  struct packet_t {
    std::uint16_t sequence_number;
    std::uint32_t timestamp_ms;
    std::uint32_t ssrc;
    std::string_view payload;
    bool has_timestamp;  ///< false for the 16-bit packet-type variant, which carries no usable timestamp
  };

  /**
   * @brief Parse one microphone datagram.
   * @return The header fields and payload, or nullopt when it is not an Opus microphone packet.
   */
  std::optional<packet_t> parse_packet(std::string_view datagram);

  /**
   * @brief Compute the AES-CBC IV for a microphone payload.
   */
  crypto::aes_t packet_iv(std::uint32_t key_id, std::uint16_t sequence_number);

  /**
   * @brief Decrypt (when a cipher is given) and validate one microphone payload.
   * @param cipher The session's AES-CBC cipher, or nullptr for a plaintext session.
   * @return The Opus frame, or nullopt when decryption fails or the result is not a 20 ms Opus frame.
   */
  std::optional<std::vector<std::uint8_t>> open_payload(
    crypto::cipher::cbc_t *cipher,
    std::uint32_t key_id,
    const packet_t &packet
  );
}  // namespace mic_redirect
