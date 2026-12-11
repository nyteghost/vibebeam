/**
 * @file tests/unit/test_mic_protocol.cpp
 * @brief Test the Foundation-compatible client microphone wire format (src/mic_protocol.*).
 */
#include "src/crypto.h"
#include "src/mic_protocol.h"

#include <gtest/gtest.h>
#include <opus/opus.h>

#include <array>
#include <cstring>
#include <string>
#include <vector>

namespace {
  // One 20 ms, 48 kHz mono Opus frame, as a client would send it.
  std::vector<std::uint8_t> opus_frame(std::int16_t level) {
    int error = 0;
    auto *encoder = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &error);
    EXPECT_EQ(error, OPUS_OK);
    std::vector<std::int16_t> pcm(960, level);
    std::vector<std::uint8_t> out(1275);
    const auto bytes = opus_encode(encoder, pcm.data(), 960, out.data(), (opus_int32) out.size());
    opus_encoder_destroy(encoder);
    EXPECT_GT(bytes, 0);
    out.resize(bytes);
    return out;
  }

  crypto::aes_t test_key() {
    crypto::aes_t key(16);
    for (std::size_t i = 0; i < key.size(); ++i) {
      key[i] = static_cast<std::uint8_t>(0x30 + i);
    }
    return key;
  }

  void put_le16(std::string &out, std::size_t at, std::uint16_t v) {
    out[at] = static_cast<char>(v & 0xff);
    out[at + 1] = static_cast<char>(v >> 8);
  }

  void put_le32(std::string &out, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
      out[at + i] = static_cast<char>((v >> (8 * i)) & 0xff);
    }
  }

  // Mirrors sendMicrophoneOpusData() in Foundation's moonlight-common-c.
  std::string client_datagram(const std::vector<std::uint8_t> &opus, std::uint16_t seq, std::uint32_t key_id, const crypto::aes_t *key) {
    std::string datagram(12, '\0');
    datagram[0] = 0x00;
    datagram[1] = static_cast<char>(mic_redirect::PACKET_TYPE_OPUS);
    put_le16(datagram, 2, seq);
    put_le32(datagram, 4, 1000 + seq * 20u);
    put_le32(datagram, 8, mic_redirect::PACKET_MAGIC);

    if (!key) {
      datagram.append(reinterpret_cast<const char *>(opus.data()), opus.size());
      return datagram;
    }

    crypto::cipher::cbc_t cbc {*key, true};
    auto iv = mic_redirect::packet_iv(key_id, seq);
    std::vector<std::uint8_t> encrypted(crypto::cipher::round_to_pkcs7_padded(opus.size() + 1));
    const auto bytes = cbc.encrypt(std::string_view {reinterpret_cast<const char *>(opus.data()), opus.size()}, encrypted.data(), &iv);
    EXPECT_GT(bytes, 0);
    datagram.append(reinterpret_cast<const char *>(encrypted.data()), bytes);
    return datagram;
  }
}  // namespace

TEST(MicProtocol, IvIsBigEndianKeyIdPlusSequence) {
  const auto iv = mic_redirect::packet_iv(0x01020304, 0x0102);
  ASSERT_EQ(iv.size(), 16u);
  EXPECT_EQ(iv[0], 0x01);
  EXPECT_EQ(iv[1], 0x02);
  EXPECT_EQ(iv[2], 0x04);
  EXPECT_EQ(iv[3], 0x06);
  for (std::size_t i = 4; i < iv.size(); ++i) {
    EXPECT_EQ(iv[i], 0);
  }
}

TEST(MicProtocol, ParsesTheClientHeader) {
  const auto opus = opus_frame(0);
  const auto datagram = client_datagram(opus, 0x1234, 0, nullptr);
  const auto packet = mic_redirect::parse_packet(datagram);
  ASSERT_TRUE(packet);
  EXPECT_EQ(packet->sequence_number, 0x1234);
  EXPECT_EQ(packet->timestamp_ms, 1000u + 0x1234u * 20u);
  EXPECT_EQ(packet->ssrc, mic_redirect::PACKET_MAGIC);
  EXPECT_TRUE(packet->has_timestamp);
  EXPECT_EQ(packet->payload.size(), opus.size());
}

TEST(MicProtocol, RejectsOtherPacketTypesAndTruncatedPackets) {
  auto datagram = client_datagram(opus_frame(0), 1, 0, nullptr);
  datagram[1] = 0x62;
  EXPECT_FALSE(mic_redirect::parse_packet(datagram));
  EXPECT_FALSE(mic_redirect::parse_packet(std::string_view {"\x00\x61\x01\x00", 4}));
  EXPECT_FALSE(mic_redirect::parse_packet(std::string(12, '\0')));
}

TEST(MicProtocol, ParsesTheSixteenBitTypeVariant) {
  const auto opus = opus_frame(0);
  std::string datagram(13, '\0');
  put_le16(datagram, 1, 0x5504);
  put_le16(datagram, 3, 7);
  put_le32(datagram, 9, mic_redirect::PACKET_MAGIC);
  datagram.append(reinterpret_cast<const char *>(opus.data()), opus.size());
  const auto packet = mic_redirect::parse_packet(datagram);
  ASSERT_TRUE(packet);
  EXPECT_EQ(packet->sequence_number, 7);
  EXPECT_FALSE(packet->has_timestamp);
  EXPECT_EQ(packet->payload.size(), opus.size());
}

TEST(MicProtocol, DecryptsWhatTheClientEncrypts) {
  const auto key = test_key();
  constexpr std::uint32_t key_id = 0xfffffff0;  // the IV sum wraps
  for (std::uint16_t seq : {std::uint16_t {0}, std::uint16_t {1}, std::uint16_t {40}, std::uint16_t {65535}}) {
    const auto opus = opus_frame(static_cast<std::int16_t>(seq % 1000));
    const auto datagram = client_datagram(opus, seq, key_id, &key);
    const auto packet = mic_redirect::parse_packet(datagram);
    ASSERT_TRUE(packet);
    EXPECT_EQ(packet->payload.size() % 16, 0u);

    crypto::cipher::cbc_t cbc {key, true};
    const auto opened = mic_redirect::open_payload(&cbc, key_id, *packet);
    ASSERT_TRUE(opened) << "sequence " << seq;
    EXPECT_EQ(*opened, opus);
  }
}

TEST(MicProtocol, RejectsTheWrongKeyOrKeyId) {
  const auto key = test_key();
  const auto opus = opus_frame(100);
  const auto datagram = client_datagram(opus, 9, 77, &key);
  const auto packet = mic_redirect::parse_packet(datagram);
  ASSERT_TRUE(packet);

  auto other_key = key;
  other_key[0] ^= 0x55;
  crypto::cipher::cbc_t wrong_key {other_key, true};
  const auto with_wrong_key = mic_redirect::open_payload(&wrong_key, 77, *packet);
  EXPECT_TRUE(!with_wrong_key || *with_wrong_key != opus);

  crypto::cipher::cbc_t right_key {key, true};
  const auto with_wrong_id = mic_redirect::open_payload(&right_key, 78, *packet);
  EXPECT_TRUE(!with_wrong_id || *with_wrong_id != opus);
}

TEST(MicProtocol, PlaintextPayloadMustBeAnOpusFrame) {
  const auto opus = opus_frame(0);
  // packet_t views the datagram, so keep the datagram alive.
  const auto datagram = client_datagram(opus, 1, 0, nullptr);
  const auto good = mic_redirect::parse_packet(datagram);
  ASSERT_TRUE(good);
  const auto opened = mic_redirect::open_payload(nullptr, 0, *good);
  ASSERT_TRUE(opened);
  EXPECT_EQ(*opened, opus);

  std::string junk(12, '\0');
  junk[1] = static_cast<char>(mic_redirect::PACKET_TYPE_OPUS);
  // TOC 0x60: a single 10 ms hybrid frame, which is not the 20 ms frame the protocol carries.
  junk.push_back('\x60');
  junk.append(40, '\x11');
  const auto bad = mic_redirect::parse_packet(junk);
  ASSERT_TRUE(bad);
  EXPECT_FALSE(mic_redirect::open_payload(nullptr, 0, *bad));
}
