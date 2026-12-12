/**
 * @file tests/unit/test_nvenc_plane_layout.cpp
 * @brief Test NVENC input buffer plane layout helper.
 */
#include <gmock/gmock.h>

#include "src/nvenc/nvenc_plane_layout.h"
#include "src/nvenc/nvenc_utils.h"
#include "src/platform/common.h"

TEST(NvencPlaneLayout, Nv12MatchesTodaysLayout) {
  auto l = nvenc::plane_layout(NV_ENC_BUFFER_FORMAT_NV12, 1920, 1080, 2048);
  ASSERT_TRUE(l);
  EXPECT_EQ(l->count, 2);
  EXPECT_EQ(l->planes[0].offset, 0u);
  EXPECT_EQ(l->planes[0].width_bytes, 1920u);
  EXPECT_EQ(l->planes[0].rows, 1080u);
  EXPECT_EQ(l->planes[1].offset, 2211840u);
  EXPECT_EQ(l->planes[1].width_bytes, 1920u);
  EXPECT_EQ(l->planes[1].rows, 540u);
  EXPECT_EQ(l->allocation_rows, 1620u);
}

TEST(NvencPlaneLayout, P010MatchesTodaysLayout) {
  auto l = nvenc::plane_layout(NV_ENC_BUFFER_FORMAT_YUV420_10BIT, 1920, 1080, 4096);
  ASSERT_TRUE(l);
  EXPECT_EQ(l->count, 2);
  EXPECT_EQ(l->planes[0].offset, 0u);
  EXPECT_EQ(l->planes[0].width_bytes, 3840u);
  EXPECT_EQ(l->planes[0].rows, 1080u);
  EXPECT_EQ(l->planes[1].offset, 4423680u);
  EXPECT_EQ(l->planes[1].width_bytes, 3840u);
  EXPECT_EQ(l->planes[1].rows, 540u);
  EXPECT_EQ(l->allocation_rows, 1620u);
}

TEST(NvencPlaneLayout, Yuv444HasThreeFullPlanes) {
  auto l = nvenc::plane_layout(NV_ENC_BUFFER_FORMAT_YUV444, 1920, 1080, 2048);
  ASSERT_TRUE(l);
  EXPECT_EQ(l->count, 3);
  const std::size_t offsets[] = {0, 2211840, 4423680};
  for (int p = 0; p < 3; ++p) {
    EXPECT_EQ(l->planes[p].offset, offsets[p]);
    EXPECT_EQ(l->planes[p].width_bytes, 1920u);
    EXPECT_EQ(l->planes[p].rows, 1080u);
  }
  EXPECT_EQ(l->allocation_rows, 3240u);
}

TEST(NvencPlaneLayout, Yuv444TenBitHasThreeFullPlanes) {
  auto l = nvenc::plane_layout(NV_ENC_BUFFER_FORMAT_YUV444_10BIT, 1920, 1080, 4096);
  ASSERT_TRUE(l);
  EXPECT_EQ(l->count, 3);
  const std::size_t offsets[] = {0, 4423680, 8847360};
  for (int p = 0; p < 3; ++p) {
    EXPECT_EQ(l->planes[p].offset, offsets[p]);
    EXPECT_EQ(l->planes[p].width_bytes, 3840u);
    EXPECT_EQ(l->planes[p].rows, 1080u);
  }
  EXPECT_EQ(l->allocation_rows, 3240u);
}

TEST(NvencPlaneLayout, OddHeightUsesIntegerHalf) {
  auto l = nvenc::plane_layout(NV_ENC_BUFFER_FORMAT_NV12, 1920, 1081, 2048);
  ASSERT_TRUE(l);
  EXPECT_EQ(l->planes[1].rows, 540u);
  EXPECT_EQ(l->allocation_rows, 1621u);
}

TEST(NvencPlaneLayout, UnsupportedFormatIsRejected) {
  EXPECT_FALSE(nvenc::plane_layout(NV_ENC_BUFFER_FORMAT_ARGB, 1920, 1080, 2048));
}

TEST(NvencFormatMapping, Yuv444pMapsToPlanarYuv444) {
  EXPECT_EQ(nvenc::nvenc_format_from_sunshine_format(platf::pix_fmt_e::yuv444p), NV_ENC_BUFFER_FORMAT_YUV444);
  EXPECT_EQ(nvenc::nvenc_format_from_sunshine_format(platf::pix_fmt_e::yuv444p16), NV_ENC_BUFFER_FORMAT_YUV444_10BIT);
  EXPECT_EQ(nvenc::nvenc_format_from_sunshine_format(platf::pix_fmt_e::nv12), NV_ENC_BUFFER_FORMAT_NV12);
  EXPECT_EQ(nvenc::nvenc_format_from_sunshine_format(platf::pix_fmt_e::p010), NV_ENC_BUFFER_FORMAT_YUV420_10BIT);
}

TEST(NvencFormatMapping, Yuv444pHasAName) {
  EXPECT_EQ(platf::from_pix_fmt(platf::pix_fmt_e::yuv444p), "yuv444p");
}
