# YUV 4:4:4 on the Linux native NVENC encoder — design

Date: 2026-12-12. Status: draft for approval. Branch: `feat/linux-nvenc-yuv444` (from `master` e6d54f7a8).

## Intent

The owner streams into this Linux host (CachyOS, RTX 3080, driver 620.x) from a remote Windows client
(Vibelight). Desktop work over the stream shows the usual 4:2:0 artifacts: colored text and thin
UI lines get blurry or fringed, because color is sent at half resolution in each direction.
Vibelight already has a "YUV 4:4:4" option, and the host already supports 4:4:4 on Windows NVENC
and in the CPU software encoder. On Linux, though, the hardware NVENC path refuses 4:4:4, so the
only way to get it is the slow software encoder.

Goal: the Linux native NVENC encoder (`encoder_t nvenc` under `__linux__ && SUNSHINE_BUILD_CUDA`)
encodes H.264 and HEVC in 4:4:4, both 8-bit SDR and 10-bit HDR, whenever the GPU supports it and
the client asks for it.

## How it works today

1. Capture produces an RGB GL texture (KMS/KWin/Gamescope dmabuf, imported through EGL).
   Cursor blending, the CRTC gamma/output LUT and NVIDIA TrueHDR all run on that RGB texture.
2. `egl::sws_t::convert(frame_buf_t&)` (`src/platform/linux/graphics.cpp`) runs two passes:
   `ConvertY.frag` writes full-size Y into one target, and `ConvertUV.vert/.frag` writes interleaved
   UV at half width and half height (averaging neighbouring pixels) into a second target. Targets come
   from `egl::create_target()`: R8 + RG8 for NV12, or R16 + RG16 for P010.
3. In the native backend (`src/platform/linux/cuda.cpp`, the class whose `init()` starts near
   line 664 and `convert()` near line 810), CUDA maps the two GL textures and
   `cuMemcpy2DAsync`s them into one pitched CUDA buffer owned by `nvenc::nvenc_cuda`
   (`src/nvenc/nvenc_cuda.cpp`, `create_and_register_input_buffer()`). That buffer is allocated at
   `height * 1.5` rows and registered with NVENC as `NV12` or `YUV420_10BIT`.
4. `nvenc_base` (shared with Windows) already configures 4:4:4: it checks
   `NV_ENC_CAPS_SUPPORT_YUV444_ENCODE`, sets `chromaFormatIDC = 3`, and picks the H.264
   High 4:4:4 profile and the HEVC FREXT profile from the buffer format.
5. `video.cpp` declares the Linux `nvenc` encoder with `pix_fmt_e::unknown` for both 4:4:4 formats
   and without `YUV444_SUPPORT`. So `make_encode_session` returns nothing when
   `chromaSamplingType == 1`, the probe never sets `encoder_t::YUV444`, and nvhttp never advertises
   4:4:4 for this encoder (`yuv444_for_codec`, `nvhttp.cpp` ~4502).

## Goals

- 4:4:4 H.264 (8-bit) and HEVC (8-bit and 10-bit HDR) on the Linux native NVENC encoder.
- Advertised to clients only when the startup probe confirms it on the actual GPU. On an RTX 3080,
  AV1 4:4:4 must probe as unsupported and stay unadvertised.
- Identical color handling to 4:2:0: same color matrix and range (`apply_colorspace`), output LUT,
  TrueHDR, HDR metadata and cursor.
- No client changes. Vibelight already sends `chromaSamplingType` and sizes its default bitrate for
  4:4:4.

## Non-goals

- The FFmpeg-based `nvenc_legacy` encoder and `cuda::cuda_t` (FFmpeg hwframe path, NV12-only).
- VAAPI (AMD/Intel). It shares `egl::sws_t`, so this work will make 4:4:4 easier there later,
  but enabling it is a separate change.
- The CUDA kernel path in `cuda.cu` (`RGBA_to_NV12`, RAM capture into FFmpeg frames).
- AV1 4:4:4. If a future GPU probes as supporting it, it works for free, but it is not tested here.
- Windows and Vibelight changes.

## Anti-goals (failure even if 4:4:4 works)

- Any change to the output or cost of 4:2:0 sessions: same passes, same copies, same latency.
- Color shifts in 4:4:4 compared with 4:2:0 (wrong matrix, range, or plane order such as U/V
  swapped).
- Advertising 4:4:4 the GPU cannot encode, which would make sessions fail at stream start.
- A 4:4:4 request that is refused should fall back the way it does today: the encoder is unavailable
  for that config and the client is told 4:4:4 isn't supported. It must not crash or wedge the
  session controller.

## Approaches considered

1. **Chosen: render three full-size planes in GL, register a planar 4:4:4 buffer with NVENC.**
   Add a 4:4:4 conversion that writes Y, U and V as separate full-size single-channel textures
   (R8 or R16), and copy them into an NVENC input buffer laid out as three stacked planes:
   `NV_ENC_BUFFER_FORMAT_YUV444` for 8-bit, `NV_ENC_BUFFER_FORMAT_YUV444_10BIT` for 10-bit.
   This mirrors the Windows "planar" 4:4:4 shaders and reuses the existing map → `cuMemcpy2DAsync`
   flow with a third plane. Cost: chroma bandwidth doubles in 4:4:4 sessions only.
2. Two targets (Y plus full-size interleaved UV, like NV24), with a CUDA kernel splitting UV into U
   and V. NVENC has no semi-planar 4:4:4 input format, so this adds a kernel and a copy for no gain.
   Rejected.
3. Give NVENC RGB (`ABGR`/`ABGR10`) and let it convert. Smallest change, but NVENC's internal color
   conversion bypasses the host's matrix and range choice, HDR PQ handling and output LUT. That breaks
   the color anti-goal. Rejected.

Packed `AYUV` (what Windows uses for 8-bit) was also considered for 8-bit: one RGBA8 target and one
pass. It was dropped so that 8-bit and 10-bit share one planar layout and one copy loop, and to
avoid packed byte-order pitfalls.

## Design

### Pixel formats

- Add `platf::pix_fmt_e::yuv444p` (8-bit planar 4:4:4). Update `from_pix_fmt()` and the
  `_CONVERT` list next to it (`src/platform/common.h` ~444), `map_pix_fmt()` (`src/video.cpp` ~7994:
  `AV_PIX_FMT_YUV444P → yuv444p`). `map_pix_fmt` has a `default:`, so the compiler will not flag it.
  Also update any exhaustive switches the compiler does flag.
- `nvenc_format_from_sunshine_format()`: `yuv444p → NV_ENC_BUFFER_FORMAT_YUV444`. The existing
  `yuv444p16 → NV_ENC_BUFFER_FORMAT_YUV444_10BIT` mapping stays. Windows keeps using `ayuv` and is
  unaffected.
- AVPixelFormat used for GL target sizing in the native backend: `yuv444p → AV_PIX_FMT_YUV444P`,
  `yuv444p16 → AV_PIX_FMT_YUV444P16`. These are 16-bit containers with the value in the high bits,
  which matches how P010 is handled today through R16 targets. `YUV444_10BIT` expects the same
  MSB-aligned 16-bit samples. *(Settled from the builder check.)* The shaders are not depth-aware.
  They write normalized floats, so an R16 target stores `value × 65535`, which is MSB-aligned.
  Range and limited/full scaling come from the color matrix (`apply_colorspace`, driven by
  `colorspace.bit_depth`), not from the AVPixelFormat depth. The AVPixelFormat depth only picks
  R8 or R16 in `create_target()` (`depth <= 8` or `<= 16`), so `YUV444P16`'s depth of 16 behaves
  like P010's depth of 10.

### GL conversion (`src/platform/linux/graphics.cpp`, shaders in `src_assets/linux/assets/shaders/opengl/`)

- `create_target()` builds one texture and framebuffer per plane of the format
  (`av_pix_fmt_count_planes`). NV12/P010 keep two planes exactly as today. YUV444P and YUV444P16
  get three full-size planes, R8 or R16 each, cleared to Y = 0 and U = V = 0.5. Today
  `create_target()` hard-codes two of everything (`gl::tex_t::make(2)`, `frame_buf_t::make(2)`,
  `GL_COLOR_ATTACHMENT0/1`), and `nv12_t` (`graphics.h` ~225) is also built by `import_target()`
  (`graphics.cpp` ~977) and used by the legacy FFmpeg class in `cuda.cpp` (~496–580, `y_res`/`uv_res`,
  `resources[2]` at ~539). *My call:* `nv12_t` gets a plane count (2 or 3) and arrays sized to 3.
  `import_target()` and the legacy class keep building and using exactly two planes, unchanged. The
  builder must not change behaviour for two-plane formats.
- `sws_t` gains a 4:4:4 mode, chosen when it is created from the target format:
  - Y pass: unchanged (`ConvertY.frag`).
  - Chroma: full-size U and V, one RGB sample per output pixel with no averaging. Each sample goes
    through the same output-LUT lookup and the `ColorMatrix` block as `ConvertUV.frag`. One pass with
    two color attachments, or one pass per plane, is the builder's call. Every chroma viewport is
    full size, not `/(x+1)`.
  - `blank()` and the `program[]` indices used for the cursor (`program[2]`) must keep working.
    Today index 0 is Y, 1 is UV and 2 is the cursor, and `convert()` loops `x < 2` with a
    `/(x+1)` viewport. The color-matrix binds (~1103, ~1279) and the `width_i` uniform setup
    (~1225, only for `ConvertUV`) assume that layout. *My call:* keep 0, 1 and 2 as they are, and add
    the 4:4:4 chroma program(s) at new indices (3, and 4 if per-plane). Bind the color matrix and the
    `image`/`output_lut` uniforms on them the same way. The 4:4:4 chroma shader does not need
    `width_i`. `convert()` chooses its pass list from the mode.
- In 4:2:0 mode the shaders, the number of passes and the uniforms are unchanged.

### NVENC input (`src/nvenc/nvenc_cuda.cpp`)

- `create_and_register_input_buffer()` accepts `YUV444` and `YUV444_10BIT`, and allocates
  `height * 3` rows for them (keep `height * 1.5` for NV12/P010). Width in bytes is
  `width * bytes_per_sample`: 1 for 8-bit, 2 for 10-bit.
- Plane layout: plane `p` starts at `p * pitch * height`, same pitch for all planes, in Y, U, V
  order.

### Native backend (`src/platform/linux/cuda.cpp`)

- `init()`: accept `yuv444p` and `yuv444p16` and map them to the AVPixelFormats above. Register one
  `CUgraphicsResource` per target plane (two or three) rather than fixed `y_res` and `uv_res`.
- `convert()` (~849, currently `resources[2]`): map all registered planes in one `graphics_mapping_t` call. Copy each plane with the
  generalized offset, width and height, derived from `av_pix_fmt_desc_get(sw_format)` and the plane
  count, so the 4:2:0 arithmetic is unchanged.
- Put the per-plane offset, width and height arithmetic in a small pure helper, so it can be unit
  tested without a GPU. *My call:* make it a header-only helper in `src/nvenc/` keyed on
  `NV_ENC_BUFFER_FORMAT` (no CUDA, GL or FFmpeg includes), for example
  `nvenc::plane_layout(NV_ENC_BUFFER_FORMAT, width, height, pitch)`. It returns the plane count and,
  per plane, the offset, width in bytes and rows, plus total allocation rows. Both
  `nvenc_cuda.cpp` (allocation) and `cuda.cpp` (copies) use it. Its tests go in the existing
  `test_nvenc_api.cpp` target (`tests/CMakeLists.txt` ~628), which has no product sources, or in a
  sibling file in the same target.

### Encoder declaration and probing (`src/video.cpp`)

- Linux `encoder_t nvenc`: platform formats become `nv12, p010, yuv444p, yuv444p16`, and the flags
  gain `YUV444_SUPPORT`.
- The existing probe logic does the rest. H.264 4:4:4 is probed separately, and HEVC/AV1 4:4:4 is
  probed after 4:2:0 HDR (`test_hdr_and_yuv444`). `nvenc_base` rejects formats whose
  `NV_ENC_CAPS_SUPPORT_YUV444_ENCODE` is false.
- Check that a failed 4:4:4 probe tears the encoder down cleanly
  (`prepare_to_destroy`/`OWNER_THREAD_TEARDOWN`). Probe failures are expected here; AV1 4:4:4 on Ampere
  always fails.
- *Settled from the builder check.* HEVC and AV1 4:4:4 (8-bit as well as 10-bit) are probed only
  inside the "HDR accepted" branch (`video.cpp` ~7322–7382). If the capture backend rejects HDR,
  the else branch clears `hevc[YUV444]` too, so only H.264 4:4:4 would be advertised. *My call:*
  leave this shared probe code (Windows uses it too) unchanged. On the owner's host the HDR probe
  passes: the 2026-12-12 journal shows the probe creating a 10-bit HEVC encoder, and real sessions
  use KMS capture with the native backend. So H.264 and HEVC 4:4:4 are both reachable there. A
  separate SDR HEVC 4:4:4 probe for HDR-less backends (stock Gamescope) is a possible follow-up.
- Only KMS capture reaches the native backend. `make_nvenc_encode_device` is overridden only in
  `kmsgrab.cpp` (~2358) and the CUDA probe/black display (`cuda.cpp` ~973). KWin, PipeWire and wlr
  capture use FFmpeg paths and are out of scope. The owner's sessions log
  `Screencasting with KMS` followed by `NvEnc: experimental native CUDA backend initialized`.
- Fallback: the encoder list on Linux+CUDA is `nvenc` then `nvenc_legacy` (`video.cpp` ~2719). The
  advertised capabilities come from whichever encoder the probe picked. If `nvenc_legacy` is picked,
  for example because native init failed, it lacks `YUV444_SUPPORT`, so 4:4:4 is not advertised and
  the client never asks for it. No session can end up on legacy 4:2:0 while the client believes
  it has 4:4:4.

## Testing

Unit (GTest, no GPU needed):
- `nvenc_format_from_sunshine_format(yuv444p) == NV_ENC_BUFFER_FORMAT_YUV444`, and the existing
  mappings are unchanged.
- Plane-layout helper: NV12, P010, YUV444P and YUV444P16 at 1920x1080 with a non-trivial pitch
  (for example 2048). Expected plane count, offsets, `WidthInBytes`, heights, and total allocation
  rows (1.5×h compared with 3×h).
- `from_pix_fmt(yuv444p)` returns a name.

On the real host (this PC, owner present), recorded in the PR:
- Startup log: the encoder capability line (`nvhttp.cpp` ~920) shows `yuv444=[1,1,0]` for
  H.264/HEVC/AV1 on the 3080, and `NvEnc` logs ` yuv444` on the created encoder.
- 4:2:0 regression: stream as before and confirm identical behaviour and no new log errors.
  Spot-check encode latency in the stats overlay.
- 4:4:4: Vibelight with YUV 4:4:4 ticked, H.264 and HEVC, SDR. A test image with 1-px red/blue text
  and thin colored lines must look sharp, without the 4:2:0 fringing. Check for no green/purple
  color shift, which would point to U/V order or a range error.
- 10-bit 4:4:4 HEVC with HDR on, if the capture backend supports HDR. Check colors match the 4:2:0
  HDR stream.
- Asking for AV1 with 4:4:4 must not break the session. The client should not be offered 4:4:4 for
  AV1.

## Constraints

- C++23, g++-14, CUDA. Build with the existing `build/` configuration: Ninja,
  `-DCMAKE_CUDA_HOST_COMPILER=/usr/bin/g++-14`.
- GLSL `#version 300 es`, matching the existing shaders.
- The owner's client decodes 4:4:4 only if the work PC's GPU supports HEVC/H.264 4:4:4 decode
  (NVIDIA RTX 30+, Intel 11th-gen+). That is outside this change. The owner has been told.
- Installing for live testing uses the local pacman package recipe
  (`_knowledge/Projects/vibebeam/notes/2026-12-11-speedtest-and-local-package.md`). Installing stops
  the host, so the owner must not be streaming in when it happens.

## Calls made after the builder check

- Keep the shared HEVC/AV1 4:4:4 probe structure (see Encoder declaration and probing).
- `nv12_t` gets a plane count; two-plane users are unchanged.
- New program indices for 4:4:4 chroma; 0, 1 and 2 keep their meaning.
- Header-only `nvenc::plane_layout` helper, tested in the existing `test_nvenc_api` target.
- Hardware check: there is no GPU test before the owner-present run. The plan does that run as soon
  as the backend compiles, before the polishing work. It checks the probe's `yuv444=[…]` line
  and one 4:4:4 session, so a wrong NVENC plane-layout guess shows up early.

## Left to the builder

- One chroma pass with multiple render targets, or one pass per plane.
- How to restructure `nv12_t`, `y_res` and `uv_res` into plane arrays, and naming.
- Whether the 4:4:4 chroma shader is a new file or a variant of `ConvertUV` selected by a define.
