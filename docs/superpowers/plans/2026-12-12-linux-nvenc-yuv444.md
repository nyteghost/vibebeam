# YUV 4:4:4 on the Linux native NVENC encoder — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The Linux native NVENC encoder encodes H.264 and HEVC in 4:4:4 (8-bit, and 10-bit HDR for HEVC) when the GPU supports it and the client asks for it.

**Architecture:** The GL color conversion gets a 4:4:4 mode that renders Y, U and V as three full-size single-channel textures. The native CUDA backend copies them into a planar `NV_ENC_BUFFER_FORMAT_YUV444` / `YUV444_10BIT` input buffer, and the Linux `nvenc` encoder declares 4:4:4 so the existing startup probe tests and advertises it. A header-only plane-layout helper holds all per-plane offset and size arithmetic, so it is unit-testable without a GPU.

**Tech Stack:** C++23 (g++-14), CUDA driver API, OpenGL ES 3.0 / GLSL `#version 300 es` via EGL, NVENC SDK headers (`third-party/nv-codec-headers`), FFmpeg pixel-format descriptors, GTest/CTest, CMake + Ninja.

**Spec:** `docs/superpowers/specs/2026-12-12-linux-nvenc-yuv444-design.md` (approved 2026-12-12)

## Global Constraints

- Work only in worktree `/home/nyteghost/work/projects/vibebeam/.worktrees/linux-nvenc-yuv444`, branch `feat/linux-nvenc-yuv444`. Never switch branches in `/home/nyteghost/work/projects/vibebeam`, which stays on `feat/bottleneck-check`.
- Commits: `git -c user.name=nyteghost -c user.email=nytemmo@gmail.com commit …`, message ending in `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`. Ask the owner before any push.
- 4:2:0 sessions must not change: same shaders, passes, uniforms, copies and allocation (`height + height/2` rows).
- Two-plane users of `nv12_t` (`import_target()`, the legacy FFmpeg class in `cuda.cpp` ~496–580) keep exactly two planes and their current behaviour.
- `program[]` indices 0 (Y), 1 (UV) and 2 (cursor) keep their meaning; 4:4:4 chroma programs go at new indices.
- Plane order in the NVENC buffer is Y, U, V. Plane `p` starts at `p * pitch * height`, with the same pitch for all planes.
- 10-bit samples are MSB-aligned in 16 bits; R16 render targets already store them that way. Range scaling stays in the color matrix.
- Out of scope: `nvenc_legacy`, VAAPI, `cuda.cu` kernels, AV1 4:4:4, Windows, Vibelight, and the shared HDR/4:4:4 probe structure in `video.cpp`.
- Shaders: GLSL `#version 300 es`, in `src_assets/linux/assets/shaders/opengl/`, loaded through `SUNSHINE_SHADERS_DIR` like the existing ones.
- Installing a package stops the host and disconnects any stream, so it is done only with the owner present at the PC, never while they are streaming in.

## Review Focus

1. U and V swapped, or the wrong range, in 4:4:4 shows as a green/purple tint or washed-out color. Expect 4:4:4 color to match 4:2:0 exactly. Pinned by Task 5 step 4 (side-by-side test pattern).
2. A 4:2:0 regression in the shared `create_target()`, `sws_t::convert()` or the legacy class breaks every normal stream. Expect 4:2:0 to be byte-for-byte the same path. Pinned by Task 3 step 4 (two-plane code review checklist) and Task 5 step 3 (4:2:0 session).
3. Client resolution differs from the display (letterbox offsets), e.g. a 1920x1080 client on the 2560x1440 DP-1. In 4:4:4, chroma must use the full, unhalved viewport offset and size, or color drifts from luma. Pinned by Task 5 step 5.
4. Probe failure teardown: AV1 4:4:4 always fails on the 3080. Expect a clean refusal with no CUDA errors, leaks or wedged probe. Pinned by Task 5 step 2 (log check) and step 6.
5. Cursor and blank frames in 4:4:4: `blank()` (display off/black frame) and cursor compositing go through `convert()`. Expect a visible cursor and black (not green) blank frames. Pinned by Task 5 step 4.

---

### Task 1: Worktree build and the plane-layout helper

**Files:**
- Create: `src/nvenc/nvenc_plane_layout.h`
- Create: `tests/unit/test_nvenc_plane_layout.cpp`
- Modify: `tests/CMakeLists.txt` (add the new file to `test_fast_nvenc_api` `TEST_SOURCES`, ~line 624)

**Interfaces:**
- Produces, in `namespace nvenc`, header-only, includes only `<array>`, `<cstddef>`, `<cstdint>`, `<optional>` and `<ffnvcodec/nvEncodeAPI.h>`:
  ```cpp
  struct plane_t { std::size_t offset; std::size_t width_bytes; std::uint32_t rows; };
  struct plane_layout_t { int count; std::array<plane_t, 3> planes; std::uint32_t allocation_rows; };
  constexpr std::optional<plane_layout_t> plane_layout(NV_ENC_BUFFER_FORMAT format, std::uint32_t width, std::uint32_t height, std::size_t pitch);
  ```
  Supported: `NV12`, `YUV420_10BIT`, `YUV444`, `YUV444_10BIT`. Anything else returns `std::nullopt`. 4:2:0 chroma rows are `height / 2` (integer division) and allocation is `height + height / 2`, matching today's code. 4:4:4 allocation is `3 * height`.

- [ ] **Step 1: Configure a build directory for the worktree (run in background, it is long)**

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=ON \
  -DCMAKE_CXX_COMPILER=/usr/bin/g++-14 -DCMAKE_CUDA_HOST_COMPILER=/usr/bin/g++-14 \
  -DCMAKE_INSTALL_PREFIX=/usr -DVIBESHINE_KWIN_GPU_LIBRARY_INSTALL_DIR=/usr/lib \
  -DSUNSHINE_ENABLE_NV_TRUEHDR=ON > build-configure.log 2>&1
```
Expected: exit 0. `build/` and the logs are untracked; add `build/`, `build*.log` and `pkg-local/` to `.git/info/exclude` if they show in `git status`.

- [ ] **Step 2: Write the failing tests** in `tests/unit/test_nvenc_plane_layout.cpp` (1920x1080 throughout):

```cpp
TEST(NvencPlaneLayout, Nv12MatchesTodaysLayout) {            // pitch 2048
  auto l = nvenc::plane_layout(NV_ENC_BUFFER_FORMAT_NV12, 1920, 1080, 2048);
  ASSERT_TRUE(l);
  EXPECT_EQ(l->count, 2);
  EXPECT_EQ(l->planes[0].offset, 0u);       EXPECT_EQ(l->planes[0].width_bytes, 1920u); EXPECT_EQ(l->planes[0].rows, 1080u);
  EXPECT_EQ(l->planes[1].offset, 2211840u); EXPECT_EQ(l->planes[1].width_bytes, 1920u); EXPECT_EQ(l->planes[1].rows, 540u);
  EXPECT_EQ(l->allocation_rows, 1620u);
}
// P010MatchesTodaysLayout: YUV420_10BIT, pitch 4096 -> count 2; plane1 offset 4423680, width_bytes 3840, rows 540; plane0 width_bytes 3840; allocation 1620
// Yuv444HasThreeFullPlanes: YUV444, pitch 2048 -> count 3; offsets 0, 2211840, 4423680; each width_bytes 1920, rows 1080; allocation 3240
// Yuv444TenBitHasThreeFullPlanes: YUV444_10BIT, pitch 4096 -> count 3; offsets 0, 4423680, 8847360; each width_bytes 3840, rows 1080; allocation 3240
// OddHeightUsesIntegerHalf: NV12 1920x1081 pitch 2048 -> plane1 rows 540, allocation 1621
// UnsupportedFormatIsRejected: NV_ENC_BUFFER_FORMAT_ARGB -> std::nullopt
```

- [ ] **Step 3: Run them and confirm they fail**

Run: `cmake --build build --target test_fast_nvenc_api 2>&1 | tail -5`
Expected: compile error, `nvenc_plane_layout.h` not found.

- [ ] **Step 4: Implement `nvenc::plane_layout` in `src/nvenc/nvenc_plane_layout.h`**

Bytes per sample are 1 for `NV12`/`YUV444` and 2 for the 10-bit formats. The 4:2:0 UV plane is interleaved at half width, so its `width_bytes` equals the luma `width_bytes`.

- [ ] **Step 5: Run the tests and confirm they pass**

Run: `cmake --build build --target test_fast_nvenc_api && ./build/tests/test_fast_nvenc_api --gtest_filter='NvencPlaneLayout*'` (if the binary is elsewhere, find it with `find build -name test_fast_nvenc_api -type f`).
Expected: 6 tests PASS, and the existing `NvencApiTest` tests still pass.

- [ ] **Step 6: Commit** `src/nvenc/nvenc_plane_layout.h tests/unit/test_nvenc_plane_layout.cpp tests/CMakeLists.txt` with the message `feat(nvenc): add plane layout helper for planar 4:4:4 input`.

### Task 2: Pixel-format plumbing for 8-bit planar 4:4:4

**Files:**
- Modify: `src/platform/common.h` (`pix_fmt_e` ~423, `from_pix_fmt` `_CONVERT` list ~440)
- Modify: `src/nvenc/nvenc_utils.cpp` (`nvenc_format_from_sunshine_format`)
- Modify: `src/video.cpp` (`map_pix_fmt` ~7994)
- Test: `tests/unit/test_nvenc_plane_layout.cpp`, or wherever the mapping links (see step 1)

**Interfaces:**
- Produces: `platf::pix_fmt_e::yuv444p`, added just before `yuv444p16`. `from_pix_fmt(yuv444p) == "yuv444p"`. `nvenc_format_from_sunshine_format(yuv444p) == NV_ENC_BUFFER_FORMAT_YUV444`. `map_pix_fmt(AV_PIX_FMT_YUV444P) == yuv444p`. Existing mappings are unchanged.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(NvencFormatMapping, Yuv444pMapsToPlanarYuv444) {
  EXPECT_EQ(nvenc::nvenc_format_from_sunshine_format(platf::pix_fmt_e::yuv444p), NV_ENC_BUFFER_FORMAT_YUV444);
  EXPECT_EQ(nvenc::nvenc_format_from_sunshine_format(platf::pix_fmt_e::yuv444p16), NV_ENC_BUFFER_FORMAT_YUV444_10BIT);
  EXPECT_EQ(nvenc::nvenc_format_from_sunshine_format(platf::pix_fmt_e::nv12), NV_ENC_BUFFER_FORMAT_NV12);
  EXPECT_EQ(nvenc::nvenc_format_from_sunshine_format(platf::pix_fmt_e::p010), NV_ENC_BUFFER_FORMAT_YUV420_10BIT);
}
TEST(NvencFormatMapping, Yuv444pHasAName) { EXPECT_EQ(platf::from_pix_fmt(platf::pix_fmt_e::yuv444p), "yuv444p"); }
```
Linking: add `src/nvenc/nvenc_utils.cpp` to `test_fast_nvenc_api` `PRODUCT_SOURCES`. If it doesn't link (it includes `src/video_colorspace.h`), move these two tests into `tests/unit/test_video.cpp` (target `test_component_video_policy`, ~line 1488), which already links video code. Record which target you used in the commit message.

- [ ] **Step 2: Run them and confirm they fail** (expected: `yuv444p` is not a member of `pix_fmt_e`).

- [ ] **Step 3: Add the enum value, the `_CONVERT(yuv444p)` line, the `nvenc_utils.cpp` case and the `map_pix_fmt` case**, then fix any `-Wswitch` warnings the build reports.

- [ ] **Step 4: Run the tests and confirm they pass.** Also run `ctest --test-dir build -L fast --output-on-failure 2>&1 | tail -5` (if `-L` labels aren't used, run `ctest --test-dir build -R 'fast' …`). Expected: everything that passed before still passes.

- [ ] **Step 5: Commit** with the message `feat(platform): add 8-bit planar yuv444p pixel format`.

### Task 3: GL 4:4:4 conversion

**Files:**
- Create: `src_assets/linux/assets/shaders/opengl/ConvertUV444.frag`
- Modify: `src/platform/linux/graphics.h` (`nv12_t` ~225, `sws_t`)
- Modify: `src/platform/linux/graphics.cpp` (`create_target` ~1036, `sws_t::make` ~1150–1290, `sws_t::convert` ~1402, `blank`)

**Interfaces:**
- Consumes: `AV_PIX_FMT_YUV444P` / `AV_PIX_FMT_YUV444P16`, passed in as the target format by Task 4.
- Produces:
  - `nv12_t` with a `plane_count` of 2 or 3, its `tex` and `buf` arrays sized for 3.
  - `egl::create_target(w, h, AV_PIX_FMT_YUV444P|YUV444P16)` returns 3 full-size planes: R8 or R16, cleared to Y = 0 and U = V = 0.5.
  - `egl::sws_t::make(…, format)` enters 4:4:4 mode when `av_pix_fmt_count_planes(format) == 3`, and `sws_t::convert(fb)` then renders 3 full-viewport planes.
  - 2-plane formats behave exactly as today.

- [ ] **Step 1: Write `ConvertUV444.frag`.** Same header, `ColorMatrix` block, `image`/`output_lut` uniforms and `output_lut_coordinate()` as `ConvertUV.frag`. It takes one sample, `texture(image, tex)` (it uses the coordinate output of `Scene.vert`, the vertex shader `ConvertY` uses), applies the LUT per channel, and writes `layout(location = 0) out float u` and `layout(location = 1) out float v`, scaled with `range_uv` exactly like `ConvertUV.frag`. *Decision:* one pass with two color attachments (MRT). Pass 1 binds a framebuffer with planes 1 and 2 as `GL_COLOR_ATTACHMENT0/1` and `DrawBuffers` of both.

- [ ] **Step 2: Extend `create_target()` and `nv12_t`.** Plane count comes from `av_pix_fmt_count_planes(format)`. For 3 planes, every plane is full size, using `y_format` (R8 or R16). Add a framebuffer for the MRT chroma pass. `import_target()` sets `plane_count = 2`.

- [ ] **Step 3: Add 4:4:4 mode to `sws_t`.** In `make()`, compile and link `Scene.vert` + `ConvertUV444.frag` as `program[3]`, only in 4:4:4 mode. Bind `color_matrix`, `image` (unit 0) and `output_lut` (unit 1) on it like programs 0 and 1. Skip `width_i`. In `convert()`, 4:4:4 mode runs Y (`program[0]`, full viewport) and then the chroma MRT pass (`program[3]`, full viewport `offsetX, offsetY, out_width, out_height`). 4:2:0 mode runs the existing loop unchanged.

- [ ] **Step 4: Check the two-plane paths.** Confirm by reading the diff that, for 2-plane formats, the program list, viewports, uniforms and the `x < 2` loop are the same as before, and that `import_target()` and the legacy class in `cuda.cpp` compile unchanged. Then run `cmake --build build 2>&1 | tail -3`. Expected: the build succeeds with no new warnings in `graphics.cpp`.

- [ ] **Step 5: Commit** with the message `feat(linux/egl): render full-resolution YUV 4:4:4 planes`.

### Task 4: Native NVENC 4:4:4 input and encoder declaration

**Files:**
- Modify: `src/nvenc/nvenc_cuda.cpp` (`create_and_register_input_buffer`)
- Modify: `src/platform/linux/cuda.cpp` (native class: `init()` ~664, the resource members, `convert()` ~810–880)
- Modify: `src/video.cpp` (Linux `encoder_t nvenc` ~2055)

**Interfaces:**
- Consumes: `nvenc::plane_layout` (Task 1), `pix_fmt_e::yuv444p` (Task 2), and 3-plane `create_target`/`sws_t` (Task 3).
- Produces: the Linux `nvenc` encoder with platform formats `nv12, p010, yuv444p, yuv444p16` and the flags `PARALLEL_ENCODING | REF_FRAMES_INVALIDATION | YUV444_SUPPORT | OWNER_THREAD_TEARDOWN`.

- [ ] **Step 1: `nvenc_cuda.cpp`.** Accept `YUV444` and `YUV444_10BIT`. Allocate with `cuMemAllocPitch(width_bytes of plane 0, allocation_rows)` from `plane_layout`, replacing the hard-coded `height + height / 2`. Keep the "not supported" error for anything `plane_layout` rejects.

- [ ] **Step 2: `cuda.cpp` native class.**
  - `init()` maps `yuv444p → AV_PIX_FMT_YUV444P` and `yuv444p16 → AV_PIX_FMT_YUV444P16`.
  - Replace `y_res`/`uv_res` with an array of up to 3 registered resources, one per `nv12->plane_count`.
  - `convert()` maps them all in one `graphics_mapping_t`. It copies plane `p` to `input_buffer + layout.planes[p].offset`, with `WidthInBytes = layout.planes[p].width_bytes` and `Height = layout.planes[p].rows`, where the layout comes from `plane_layout(buffer_format, native_width(), native_height(), input_pitch)`.
  - Leave the legacy FFmpeg class (~496–580) untouched.

- [ ] **Step 3: `video.cpp`.** Set the Linux `nvenc` platform formats and flags to the values in Interfaces.

- [ ] **Step 4: Build and run the test suite**

Run: `cmake --build build 2>&1 | tail -3 && ctest --test-dir build --output-on-failure -j8 2>&1 | tail -8`
Expected: the build succeeds. Every test passes except the known `regression_playnite_connector_lifecycle` (missing .NET pack). Any other failure must be fixed before moving on.

- [ ] **Step 5: Commit** with the message `feat(linux/nvenc): encode planar YUV 4:4:4 on the native CUDA backend`.

### Task 5: Hardware check on the owner's host (owner present)

This task runs right after Task 4, as the spec requires. A wrong guess about NVENC's planar layout shows up here, not after polishing. Every step needs the owner at the PC, and none can run while they are streaming in.

**Files:**
- Create (untracked, git-excluded): `pkg-local/PKGBUILD`, `pkg-local/vibepollo.install`. Copy these from `/home/nyteghost/work/projects/vibebeam/pkg-local/`, then set `pkgver=2.0.2mic.r20261212`, `pkgrel=1`, and `package()` to `DESTDIR="$pkgdir" cmake --install /home/nyteghost/work/projects/vibebeam/.worktrees/linux-nvenc-yuv444/build`.

- [ ] **Step 1: Build the package.** Run `cd pkg-local && makepkg -f`. Expected: a `vibebeam-2.0.2mic.r20261212-1-x86_64.pkg.tar.zst` file, and `tar -tf` on it lists `usr/lib/libvibeshine-kwin-gpu.so` and nothing under `usr/local/lib`. Give the owner the install command; they run it with sudo:
  `sudo pacman -U /home/nyteghost/work/projects/vibebeam/.worktrees/linux-nvenc-yuv444/pkg-local/vibebeam-2.0.2mic.r20261212-1-x86_64.pkg.tar.zst`.
  Rollback: `sudo pacman -U /home/nyteghost/work/projects/vibebeam/pkg-local/vibebeam-2.0.2mic.r20261211-2-x86_64.pkg.tar.zst`.

- [ ] **Step 2: Probe log.** Run `journalctl -u vibepollo.service --since "10 min ago" --no-pager | grep -aE "encoder capabilities|yuv444|NvEnc|CUDA|error" | tail -30`. Expected: `yuv444=[1,1,0]` (H.264, HEVC, AV1), at least one `NvEnc: created encoder … yuv444` line, and no CUDA or NvEnc errors beyond a clean AV1 4:4:4 refusal.

- [ ] **Step 3: 4:2:0 regression.** The owner streams from Vibelight with YUV 4:4:4 unticked, HEVC, at their usual settings. Expected: it behaves as before; encode latency in the stats overlay is within ±0.5 ms of a pre-change session; no new journal errors.

- [ ] **Step 4: 4:4:4 picture check.** Tick YUV 4:4:4 and run HEVC, then H.264, both SDR. Show a test pattern on the host with 1-px red and blue text on white and black, plus thin colored lines. Any "chroma 4:4:4 test image" opened full-screen in a browser works; the owner picks one. Expected:
  - colored text is sharp with no 4:2:0 fringing;
  - colors match the 4:2:0 session (no tint);
  - the cursor is visible;
  - turning off the host display (or another blank-frame trigger) gives black, not green.
  - Journal shows `NvEnc: created encoder … yuv444`.

- [ ] **Step 5: Letterbox offsets.** Repeat one 4:4:4 session with the client resolution set to 1920x1080 while streaming DP-1 (2560x1440). Expected: color edges line up with luma edges across the whole frame, with no color shifted down or right.

- [ ] **Step 6: HDR and AV1.**
  - With HDR on in the client, run HEVC 4:4:4. Expected: colors match the HDR 4:2:0 stream, and the journal shows a 10-bit `yuv444` encoder.
  - With AV1 selected and 4:4:4 ticked, expected: the session starts (as 4:2:0 or falls back to another codec) with no host errors.

- [ ] **Step 7: Record results.** Fix any failure before Task 6, re-running the affected steps. Note results in `_knowledge/Projects/vibebeam/notes/2026-12-12-linux-nvenc-yuv444.md`: what was checked, the probe line, and any issues.

### Task 6: Wrap-up

**Files:**
- Modify: `_knowledge/Handoff/vibebeam.md` (new entry at the top)
- Create or modify: `_knowledge/Projects/vibebeam/notes/2026-12-12-linux-nvenc-yuv444.md`

- [ ] **Step 1: Handoff entry.** Record the branch, the worktree path, status (built, hardware-checked, not merged), what changed, the follow-ups (SDR-only HEVC 4:4:4 probe for HDR-less backends; VAAPI 4:4:4 could reuse the 3-plane `sws_t`), and the package rollback path.

- [ ] **Step 2: Ask the owner** whether to push `feat/linux-nvenc-yuv444` and open a PR against `master` on `nyteghost/vibebeam`. If yes, end the PR body with `🤖 Generated with [Claude Code](https://claude.com/claude-code)`.
