/**
 * @file src/platform/linux/mic_output.cpp
 * @brief Virtual microphone on PulseAudio / PipeWire (pipewire-pulse).
 *
 * Creates a private null sink, exposes its monitor through module-remap-source
 * as "Vibebeam Microphone", and plays client microphone PCM into the null sink.
 * Host applications pick "Vibebeam Microphone" as their input. Both modules are
 * unloaded when the device is closed; stale copies left by a crashed host are
 * removed before new ones are created.
 */
// standard includes
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <vector>

// lib includes
#include <pulse/error.h>
#include <pulse/pulseaudio.h>
#include <pulse/simple.h>

// local includes
#include "src/logging.h"
#include "src/platform/mic_output.h"

namespace platf {
  using namespace std::literals;

  namespace {
    constexpr auto sink_name = "vibebeam_mic_sink";
    constexpr auto source_name = "vibebeam_mic";
    // A substring both module argument strings contain, used to find stale modules.
    constexpr auto module_marker = "vibebeam_mic";

    /**
     * @brief Minimal synchronous wrapper over a PulseAudio context for module management.
     */
    class pa_control_t {
    public:
      ~pa_control_t() {
        if (mainloop) {
          pa_threaded_mainloop_stop(mainloop);
        }
        if (ctx) {
          pa_context_disconnect(ctx);
          pa_context_unref(ctx);
        }
        if (mainloop) {
          pa_threaded_mainloop_free(mainloop);
        }
      }

      bool connect() {
        mainloop = pa_threaded_mainloop_new();
        if (!mainloop) {
          return false;
        }
        ctx = pa_context_new(pa_threaded_mainloop_get_api(mainloop), "vibebeam-microphone");
        if (!ctx) {
          return false;
        }
        pa_context_set_state_callback(ctx, &pa_control_t::state_cb, this);
        if (pa_context_connect(ctx, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0) {
          BOOST_LOG(error) << "Microphone: couldn't connect to the audio server: "sv << pa_strerror(pa_context_errno(ctx));
          return false;
        }
        pa_threaded_mainloop_lock(mainloop);
        if (pa_threaded_mainloop_start(mainloop) < 0) {
          pa_threaded_mainloop_unlock(mainloop);
          return false;
        }
        bool ready = false;
        for (;;) {
          const auto state = pa_context_get_state(ctx);
          if (state == PA_CONTEXT_READY) {
            ready = true;
            break;
          }
          if (!PA_CONTEXT_IS_GOOD(state)) {
            break;
          }
          pa_threaded_mainloop_wait(mainloop);
        }
        pa_threaded_mainloop_unlock(mainloop);
        if (!ready) {
          BOOST_LOG(error) << "Microphone: audio server connection failed: "sv << pa_strerror(pa_context_errno(ctx));
        }
        return ready;
      }

      /**
       * @return The module index, or PA_INVALID_INDEX on failure.
       */
      std::uint32_t load_module(const char *name, const std::string &args) {
        struct result_t {
          pa_threaded_mainloop *loop;
          std::uint32_t index = PA_INVALID_INDEX;
          bool done = false;
        } result {mainloop};

        pa_threaded_mainloop_lock(mainloop);
        auto op = pa_context_load_module(ctx, name, args.c_str(), [](pa_context *, std::uint32_t index, void *userdata) {
          auto r = static_cast<result_t *>(userdata);
          r->index = index;
          r->done = true;
          pa_threaded_mainloop_signal(r->loop, 0);
        }, &result);
        wait_locked(op, result.done);
        pa_threaded_mainloop_unlock(mainloop);

        if (result.index == PA_INVALID_INDEX) {
          BOOST_LOG(error) << "Microphone: couldn't load "sv << name << " ("sv << args << "): "sv << pa_strerror(pa_context_errno(ctx));
        }
        return result.index;
      }

      void unload_module(std::uint32_t index) {
        if (index == PA_INVALID_INDEX) {
          return;
        }
        struct result_t {
          pa_threaded_mainloop *loop;
          bool done = false;
        } result {mainloop};

        pa_threaded_mainloop_lock(mainloop);
        auto op = pa_context_unload_module(ctx, index, [](pa_context *, int, void *userdata) {
          auto r = static_cast<result_t *>(userdata);
          r->done = true;
          pa_threaded_mainloop_signal(r->loop, 0);
        }, &result);
        wait_locked(op, result.done);
        pa_threaded_mainloop_unlock(mainloop);
      }

      /**
       * @brief Indices of loaded modules whose arguments contain @p marker.
       */
      std::vector<std::uint32_t> find_modules(std::string_view marker) {
        struct result_t {
          pa_threaded_mainloop *loop;
          std::string_view marker;
          std::vector<std::uint32_t> indices;
          bool done = false;
        } result {mainloop, marker};

        pa_threaded_mainloop_lock(mainloop);
        auto op = pa_context_get_module_info_list(ctx, [](pa_context *, const pa_module_info *info, int eol, void *userdata) {
          auto r = static_cast<result_t *>(userdata);
          if (eol) {
            r->done = true;
            pa_threaded_mainloop_signal(r->loop, 0);
            return;
          }
          if (info && info->argument && std::string_view {info->argument}.find(r->marker) != std::string_view::npos) {
            r->indices.push_back(info->index);
          }
        }, &result);
        wait_locked(op, result.done);
        pa_threaded_mainloop_unlock(mainloop);
        return result.indices;
      }

    private:
      static void state_cb(pa_context *, void *userdata) {
        auto self = static_cast<pa_control_t *>(userdata);
        pa_threaded_mainloop_signal(self->mainloop, 0);
      }

      void wait_locked(pa_operation *op, const bool &done) {
        if (!op) {
          return;
        }
        while (!done && pa_operation_get_state(op) == PA_OPERATION_RUNNING) {
          pa_threaded_mainloop_wait(mainloop);
        }
        pa_operation_unref(op);
      }

      pa_threaded_mainloop *mainloop = nullptr;
      pa_context *ctx = nullptr;
    };

    class pulse_mic_output_t: public mic_output_t {
    public:
      ~pulse_mic_output_t() override {
        if (stream) {
          int pa_error = 0;
          pa_simple_drain(stream, &pa_error);
          pa_simple_free(stream);
        }
        if (control) {
          // The remap source reads the null sink's monitor, so remove it first.
          control->unload_module(source_module);
          control->unload_module(sink_module);
          BOOST_LOG(info) << "Microphone: removed the Vibebeam Microphone device"sv;
        }
      }

      bool open(std::uint32_t sample_rate, int channels) {
        control = std::make_unique<pa_control_t>();
        if (!control->connect()) {
          return false;
        }

        for (const auto stale : control->find_modules(module_marker)) {
          BOOST_LOG(info) << "Microphone: removing a stale virtual microphone module ["sv << stale << ']';
          control->unload_module(stale);
        }

        const auto channel_map = channels == 1 ? "mono"sv : "front-left,front-right"sv;
        // Keep the helper sink out of default-device selection so it never replaces the
        // speakers that host audio is captured from.
        sink_module = control->load_module(
          "module-null-sink",
          std::format(
            "sink_name={} format=s16le rate={} channels={} channel_map={} "
            "sink_properties=\"device.description='Vibebeam Microphone Input' priority.session=0 priority.driver=0 node.hidden=true\"",
            sink_name,
            sample_rate,
            channels,
            channel_map
          )
        );
        if (sink_module == PA_INVALID_INDEX) {
          return false;
        }

        source_module = control->load_module(
          "module-remap-source",
          std::format(
            "master={}.monitor source_name={} channels={} channel_map={} "
            "source_properties=\"device.description='Vibebeam Microphone' device.icon_name=audio-input-microphone\"",
            sink_name,
            source_name,
            channels,
            channel_map
          )
        );
        if (source_module == PA_INVALID_INDEX) {
          return false;
        }

        pa_sample_spec spec {PA_SAMPLE_S16LE, sample_rate, static_cast<std::uint8_t>(channels)};
        frame_bytes = pa_frame_size(&spec);

        // About 60 ms of playback buffer: enough to absorb scheduling jitter without
        // adding noticeable voice latency.
        const auto latency_bytes = static_cast<std::uint32_t>(pa_usec_to_bytes(60 * 1000, &spec));
        pa_buffer_attr attr {};
        attr.maxlength = latency_bytes * 4;
        attr.tlength = latency_bytes;
        attr.prebuf = static_cast<std::uint32_t>(-1);
        attr.minreq = static_cast<std::uint32_t>(-1);
        attr.fragsize = static_cast<std::uint32_t>(-1);

        int pa_error = 0;
        stream = pa_simple_new(nullptr, "Vibebeam", PA_STREAM_PLAYBACK, sink_name, "Client microphone", &spec, nullptr, &attr, &pa_error);
        if (!stream) {
          BOOST_LOG(error) << "Microphone: couldn't open the playback stream: "sv << pa_strerror(pa_error);
          return false;
        }

        BOOST_LOG(info) << "Microphone: created the \"Vibebeam Microphone\" input device"sv;
        return true;
      }

      int write(const std::int16_t *samples, std::size_t frame_count) override {
        int pa_error = 0;
        if (pa_simple_write(stream, samples, frame_count * frame_bytes, &pa_error) < 0) {
          BOOST_LOG(warning) << "Microphone: playback write failed: "sv << pa_strerror(pa_error);
          return -1;
        }
        return 0;
      }

    private:
      std::unique_ptr<pa_control_t> control;
      std::uint32_t sink_module = PA_INVALID_INDEX;
      std::uint32_t source_module = PA_INVALID_INDEX;
      pa_simple *stream = nullptr;
      std::size_t frame_bytes = 2;
    };
  }  // namespace

  std::unique_ptr<mic_output_t> open_mic_output(std::uint32_t sample_rate, int channels) {
    auto output = std::make_unique<pulse_mic_output_t>();
    if (!output->open(sample_rate, channels)) {
      return nullptr;
    }
    return output;
  }
}  // namespace platf
