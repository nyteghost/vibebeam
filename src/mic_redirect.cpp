/**
 * @file src/mic_redirect.cpp
 * @brief Client-to-host microphone redirection (Foundation-compatible protocol).
 */
#include "mic_redirect.h"

// standard includes
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <functional>
#include <unordered_map>
#include <unordered_set>

// lib includes
#include <boost/asio.hpp>

// local includes
#include "config.h"
#include "logging.h"
#include "mic_mixer.h"
#include "network.h"
#include "platform/common.h"
#include "platform/mic_output.h"
#include "utility.h"

namespace mic_redirect {
  using namespace std::literals;
  namespace asio = boost::asio;
  using udp = asio::ip::udp;

  bool enabled() {
    return config::audio.stream_mic;
  }

  namespace {
    struct source_t {
      std::uint32_t session_id;
      asio::ip::address client_address;
      std::uint32_t key_id;
      std::unique_ptr<crypto::cipher::cbc_t> cipher;  ///< null for a session without SS_ENC_MIC
      std::optional<udp::endpoint> endpoint;  ///< bound after the first packet that decrypts
      std::string client_name;
      bool warned_plaintext = false;
    };

    struct stats_t {
      std::uint64_t accepted = 0;
      std::uint64_t foreign = 0;
      std::uint64_t rejected = 0;
      std::uint64_t malformed = 0;
    };

    /**
     * @brief The receiver: one UDP socket, one thread, one virtual microphone, shared by all sessions.
     */
    class receiver_t {
    public:
      ~receiver_t() {
        stop_all();
      }

      // Lock order: lifecycle_mutex, then mutex. The receiver thread only ever takes mutex, so
      // joining it while holding lifecycle_mutex cannot deadlock, and a session that starts while
      // the previous receiver is still shutting down waits for its socket to close first.
      void add(std::unique_ptr<source_t> source) {
        std::lock_guard lifecycle {lifecycle_mutex};
        std::unique_lock lk {mutex};
        const auto id = source->session_id;
        sources[id] = std::move(source);
        if (!running) {
          start_locked();
        }
      }

      void remove(std::uint32_t session_id) {
        std::lock_guard lifecycle {lifecycle_mutex};
        std::thread to_join;
        {
          std::unique_lock lk {mutex};
          if (sources.erase(session_id) == 0) {
            return;
          }
          BOOST_LOG(info) << "Microphone: session "sv << session_id << " stopped sending microphone audio"sv;
          if (!sources.empty() || !running) {
            return;
          }
          to_join = stop_locked();
        }
        if (to_join.joinable()) {
          to_join.join();
        }
      }

      void stop_all() {
        std::lock_guard lifecycle {lifecycle_mutex};
        std::thread to_join;
        {
          std::unique_lock lk {mutex};
          sources.clear();
          if (running) {
            to_join = stop_locked();
          }
        }
        if (to_join.joinable()) {
          to_join.join();
        }
      }

    private:
      void start_locked() {
        io = std::make_unique<asio::io_context>();
        socket = std::make_unique<udp::socket>(*io);

        boost::system::error_code ec;
        const auto address_family = net::af_from_enum_string(config::sunshine.address_family);
        const auto bind_address = asio::ip::make_address(net::get_bind_address(address_family), ec);
        if (ec) {
          BOOST_LOG(error) << "Microphone: invalid bind address: "sv << ec.message();
          return;
        }
        const auto port = net::map_port(MIC_STREAM_PORT);
        socket->open(net::udp_protocol_for_address(bind_address), ec);
        if (!ec) {
          socket->bind(udp::endpoint(bind_address, port), ec);
        }
        if (ec) {
          BOOST_LOG(error) << "Microphone: couldn't bind UDP port "sv << port << ": "sv << ec.message();
          socket.reset();
          io.reset();
          return;
        }

        running = true;
        thread = std::thread {[this]() {
          run();
        }};
        BOOST_LOG(info) << "Microphone: listening for client microphones on UDP port "sv << port;
      }

      std::thread stop_locked() {
        running = false;
        if (io) {
          io->stop();
        }
        return std::move(thread);
      }

      void run() {
        platf::set_thread_name("mic::redirect");

        mic_mixer::mixer_t mixer;
        std::unique_ptr<platf::mic_output_t> output;
        std::array<char, 2048> buffer;
        udp::endpoint peer;
        stats_t stats;
        auto next_output_attempt = std::chrono::steady_clock::now();
        auto next_mix = std::chrono::steady_clock::now() + 20ms;
        auto next_stats = std::chrono::steady_clock::now() + 60s;
        asio::steady_timer mix_timer {*io};

        auto ensure_output = [&]() {
          if (output || std::chrono::steady_clock::now() < next_output_attempt) {
            return;
          }
          output = platf::open_mic_output(mic_mixer::sample_rate, 1);
          if (!output) {
            BOOST_LOG(warning) << "Microphone: the virtual microphone is unavailable; retrying in 5 seconds"sv;
            next_output_attempt = std::chrono::steady_clock::now() + 5s;
          }
        };

        std::function<void()> receive;
        receive = [&]() {
          socket->async_receive_from(asio::buffer(buffer), peer, [&](const boost::system::error_code &ec, std::size_t bytes) {
            if (ec == asio::error::operation_aborted) {
              return;
            }
            if (!ec) {
              handle_datagram(std::string_view {buffer.data(), bytes}, peer, mixer, stats);
            }
            receive();
          });
        };

        std::function<void()> schedule_mix;
        schedule_mix = [&]() {
          mix_timer.expires_at(next_mix);
          mix_timer.async_wait([&](const boost::system::error_code &ec) {
            if (ec == asio::error::operation_aborted) {
              return;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= next_mix + 20ms) {
              // The thread fell behind (suspend, scheduler stall): skip instead of bursting.
              const auto missed = static_cast<std::size_t>((now - next_mix) / 20ms);
              mixer.skip_playout_frames(missed);
              next_mix += 20ms * missed;
            }

            prune_mixer(mixer);
            ensure_output();
            if (auto frame = mixer.mix_next_frame(); frame && output) {
              if (output->write(frame->data(), frame->size()) < 0) {
                output.reset();
                next_output_attempt = now + 1s;
              }
            }

            if (now >= next_stats) {
              log_stats(stats, mixer.take_stats());
              next_stats = now + 60s;
            }

            next_mix += 20ms;
            schedule_mix();
          });
        };

        receive();
        schedule_mix();

        try {
          io->run();
        } catch (const std::exception &e) {
          BOOST_LOG(error) << "Microphone: receiver stopped: "sv << e.what();
        }

        log_stats(stats, mixer.take_stats());
        boost::system::error_code ec;
        socket->close(ec);
        output.reset();
        BOOST_LOG(info) << "Microphone: receiver stopped"sv;
      }

      void handle_datagram(std::string_view datagram, const udp::endpoint &peer, mic_mixer::mixer_t &mixer, stats_t &stats) {
        const auto packet = parse_packet(datagram);
        if (!packet) {
          ++stats.malformed;
          return;
        }

        const auto address = net::normalize_address(peer.address());
        std::unique_lock lk {mutex};

        // Prefer the source already bound to this endpoint, then any unbound source from the same address.
        std::vector<source_t *> candidates;
        for (auto &[id, source] : sources) {
          if (source->client_address == address && source->endpoint == peer) {
            candidates.push_back(source.get());
          }
        }
        for (auto &[id, source] : sources) {
          if (source->client_address == address && source->endpoint != peer) {
            candidates.push_back(source.get());
          }
        }
        if (candidates.empty()) {
          ++stats.foreign;
          return;
        }

        for (auto *source : candidates) {
          if (!source->cipher) {
            // An unauthenticated stream could be spoofed by anyone on the path; never play it.
            if (!source->warned_plaintext) {
              source->warned_plaintext = true;
              BOOST_LOG(warning) << "Microphone: ignoring unencrypted microphone audio from "sv << source->client_name
                                 << "; the client did not negotiate microphone encryption"sv;
            }
            continue;
          }
          auto opus = open_payload(source->cipher.get(), source->key_id, *packet);
          if (!opus) {
            continue;
          }

          if (!source->endpoint) {
            BOOST_LOG(info) << "Microphone: receiving microphone audio from "sv << source->client_name;
          }
          source->endpoint = peer;
          mixer.add_source(source->session_id);
          std::optional<std::uint32_t> timestamp;
          if (packet->has_timestamp) {
            timestamp = packet->timestamp_ms;
          }
          mixer.push_packet(source->session_id, opus->data(), opus->size(), packet->sequence_number, timestamp);
          ++stats.accepted;
          return;
        }
        ++stats.rejected;
      }

      void prune_mixer(mic_mixer::mixer_t &mixer) {
        std::unique_lock lk {mutex};
        for (auto it = mixed_sources.begin(); it != mixed_sources.end();) {
          if (!sources.contains(*it)) {
            mixer.remove_source(*it);
            it = mixed_sources.erase(it);
          } else {
            ++it;
          }
        }
        for (const auto &[id, source] : sources) {
          if (source->endpoint) {
            mixed_sources.insert(id);
          }
        }
      }

      static void log_stats(stats_t &stats, const mic_mixer::stats_t &mix) {
        if (stats.accepted + stats.rejected + stats.foreign + stats.malformed == 0) {
          return;
        }
        BOOST_LOG(debug) << "Microphone: accepted="sv << stats.accepted << " rejected="sv << stats.rejected
                         << " foreign="sv << stats.foreign << " malformed="sv << stats.malformed
                         << " late="sv << mix.late_packets << " duplicate="sv << mix.duplicate_packets
                         << " concealed="sv << mix.plc_frames << " decode_failures="sv << mix.decode_failures;
        stats = {};
      }

      std::mutex lifecycle_mutex;
      std::mutex mutex;
      std::unordered_map<std::uint32_t, std::unique_ptr<source_t>> sources;
      std::unordered_set<std::uint32_t> mixed_sources;  ///< touched only on the receiver thread under mutex
      bool running = false;
      std::unique_ptr<asio::io_context> io;
      std::unique_ptr<udp::socket> socket;
      std::thread thread;
    };

    receiver_t &receiver() {
      static receiver_t instance;
      return instance;
    }
  }  // namespace

  void add_source(
    std::uint32_t session_id,
    const asio::ip::address &client_address,
    const crypto::aes_t &key,
    std::uint32_t key_id,
    bool encrypted,
    std::string_view client_name
  ) {
    auto source = std::make_unique<source_t>();
    source->session_id = session_id;
    source->client_address = net::normalize_address(client_address);
    source->key_id = key_id;
    if (encrypted) {
      source->cipher = std::make_unique<crypto::cipher::cbc_t>(key, true);
    }
    source->client_name = client_name.empty() ? std::string {"client"} : std::string {client_name};

    BOOST_LOG(info) << "Microphone: "sv << source->client_name << " negotiated a microphone ("sv
                    << (encrypted ? "encrypted"sv : "unencrypted, will be ignored"sv) << ')';
    receiver().add(std::move(source));
  }

  void remove_source(std::uint32_t session_id) {
    receiver().remove(session_id);
  }

  void shutdown() {
    receiver().stop_all();
  }
}  // namespace mic_redirect
