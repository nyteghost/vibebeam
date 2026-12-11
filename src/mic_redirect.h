/**
 * @file src/mic_redirect.h
 * @brief Client-to-host microphone redirection (Foundation-compatible protocol).
 *
 * Moonlight clients built on Foundation Sunshine's moonlight-common-c (VoidLink,
 * Moonlight V+) send the client's microphone to the host as Opus frames over UDP:
 * an RTSP "SETUP streamid=mic" negotiates the port, and each datagram carries a
 * 12-byte RTP-like header followed by one 20 ms, 48 kHz mono Opus frame. When the
 * host advertises SS_ENC_MIC the payload is AES-128-CBC encrypted with the launch
 * session's remote-input key; the IV's first four bytes are the big-endian sum of
 * the session key ID and the packet's 16-bit sequence number, the rest are zero.
 *
 * Every active session that negotiated the microphone becomes one source. The
 * receiver decodes each source independently, mixes them, and plays the result
 * into a virtual microphone that host applications can record from.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <boost/asio/ip/address.hpp>

#include "crypto.h"
#include "mic_protocol.h"

namespace mic_redirect {
  /**
   * @brief Whether the host accepts client microphones (config audio.stream_mic).
   */
  bool enabled();

  /**
   * @brief Register a session's microphone as a mixing source.
   *
   * Starts the receiver (socket, decoder thread and virtual microphone) with the first source.
   * Datagrams are accepted only from @p client_address. A session that did not negotiate
   * encryption is registered, but its audio is always dropped: unauthenticated audio could
   * be spoofed by anyone who can reach the port.
   *
   * @param session_id The launch session ID, which identifies the source.
   * @param client_address The RTSP peer address of the session.
   * @param key The launch session's remote-input AES key.
   * @param key_id The launch session's remote-input key ID.
   * @param encrypted Whether SS_ENC_MIC was negotiated for this session.
   * @param client_name The client name, for logs.
   */
  void add_source(
    std::uint32_t session_id,
    const boost::asio::ip::address &client_address,
    const crypto::aes_t &key,
    std::uint32_t key_id,
    bool encrypted,
    std::string_view client_name
  );

  /**
   * @brief Remove a session's microphone. The receiver stops with the last source.
   */
  void remove_source(std::uint32_t session_id);

  /**
   * @brief Stop the receiver and drop every source (host shutdown).
   */
  void shutdown();
}  // namespace mic_redirect
