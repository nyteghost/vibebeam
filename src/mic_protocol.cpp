/**
 * @file src/mic_protocol.cpp
 * @brief Wire format of the Foundation-compatible client microphone stream.
 */
#include "mic_protocol.h"

#include <cstring>

#include "mic_mixer.h"
#include "utility.h"

namespace mic_redirect {
  namespace {
    constexpr std::size_t basic_header_size = 12;
    // Foundation's 16-bit packet-type variant: flags(1) type(2) seq(2) ts(4) ssrc(4).
    constexpr std::size_t extended_header_size = 13;
    constexpr std::uint16_t extended_packet_type = 0x5504;

    std::uint16_t read_le16(const char *p) {
      std::uint16_t v;
      std::memcpy(&v, p, sizeof(v));
      return util::endian::little(v);
    }

    std::uint32_t read_le32(const char *p) {
      std::uint32_t v;
      std::memcpy(&v, p, sizeof(v));
      return util::endian::little(v);
    }
  }  // namespace

  std::optional<packet_t> parse_packet(std::string_view datagram) {
    if (datagram.size() > MAX_PACKET_SIZE + 64) {
      return std::nullopt;
    }
    if (datagram.size() > extended_header_size && read_le16(datagram.data() + 1) == extended_packet_type) {
      return packet_t {
        read_le16(datagram.data() + 3),
        read_le32(datagram.data() + 5),
        read_le32(datagram.data() + 9),
        datagram.substr(extended_header_size),
        false,
      };
    }
    if (datagram.size() > basic_header_size && static_cast<std::uint8_t>(datagram[1]) == PACKET_TYPE_OPUS) {
      return packet_t {
        read_le16(datagram.data() + 2),
        read_le32(datagram.data() + 4),
        read_le32(datagram.data() + 8),
        datagram.substr(basic_header_size),
        true,
      };
    }
    return std::nullopt;
  }

  crypto::aes_t packet_iv(std::uint32_t key_id, std::uint16_t sequence_number) {
    crypto::aes_t iv(16);
    const auto iv_sequence = util::endian::big<std::uint32_t>(key_id + sequence_number);
    std::memcpy(iv.data(), &iv_sequence, sizeof(iv_sequence));
    return iv;
  }

  std::optional<std::vector<std::uint8_t>> open_payload(
    crypto::cipher::cbc_t *cipher,
    std::uint32_t key_id,
    const packet_t &packet
  ) {
    std::vector<std::uint8_t> opus;
    if (cipher) {
      auto iv = packet_iv(key_id, packet.sequence_number);
      if (cipher->decrypt(packet.payload, opus, &iv) != 0) {
        return std::nullopt;
      }
    } else {
      opus.assign(packet.payload.begin(), packet.payload.end());
    }
    if (!mic_mixer::is_valid_opus_packet(opus.data(), opus.size())) {
      return std::nullopt;
    }
    return opus;
  }

}  // namespace mic_redirect
