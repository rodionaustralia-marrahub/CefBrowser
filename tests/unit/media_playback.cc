#include "test.h"
#include "media/buffer_policy.h"
#include "media/hls.h"

#include <limits>

using namespace rb::media;

TEST(media_hls_master_and_uri_resolution) {
  const auto list = ParseM3u8(
      "\xef\xbb\xbf#EXTM3U\r\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000000,RESOLUTION=1280x720,CODECS=\"avc1,mp4a\"\r\n"
      "../720/index.m3u8\r\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000\nhttps://other.test/absolute.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=3000\n//cdn.test/scheme.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=4000\n/root/./a/../index.m3u8?q=1\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=5000\nlocal.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=6000\n?variant=6\n",
      "https://example.test/live/level/master.m3u8?token=sample");
  CHECK(list.valid && list.is_master && !list.endlist);
  CHECK_EQ(list.variants.size(), 6u);
  if (list.variants.size() != 6) return;
  CHECK_EQ(list.variants[0].url, "https://example.test/live/720/index.m3u8");
  CHECK_EQ(list.variants[0].bandwidth, 1000000);
  CHECK_EQ(list.variants[0].width, 1280);
  CHECK_EQ(list.variants[0].height, 720);
  CHECK_EQ(list.variants[0].codecs, "avc1,mp4a");
  CHECK_EQ(list.variants[1].url, "https://other.test/absolute.m3u8");
  CHECK_EQ(list.variants[2].url, "https://cdn.test/scheme.m3u8");
  CHECK_EQ(list.variants[3].url, "https://example.test/root/index.m3u8?q=1");
  CHECK_EQ(list.variants[4].url, "https://example.test/live/level/local.m3u8");
  CHECK_EQ(list.variants[5].url, "https://example.test/live/level/master.m3u8?variant=6");
}

TEST(media_hls_vod_ranges_map_and_keys) {
  const auto list = ParseM3u8(
      "#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXT-X-MEDIA-SEQUENCE:42\n"
      "#EXT-X-MAP:URI=\"../init.mp4\",BYTERANGE=\"50@0\"\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"keys/example\"\n"
      "#EXTINF:5.5,First\n#EXT-X-BYTERANGE:100@50\nmedia.mp4\n"
      "#EXT-X-KEY:METHOD=NONE\n"
      "#EXTINF:4.5,Second\n#EXT-X-BYTERANGE:90\nmedia.mp4\n"
      "#EXTINF:2,Last\nlast.mp4\n#EXT-X-ENDLIST\n",
      "https://example.test/vod/high/index.m3u8");
  CHECK(list.valid && !list.is_master && list.endlist);
  CHECK_EQ(list.target_duration, 6);
  CHECK_EQ(list.total_duration, 12);
  CHECK_EQ(list.init_segment_url, "https://example.test/vod/init.mp4");
  CHECK_EQ(list.key_method, "AES-128");
  CHECK_EQ(list.segments.size(), 3u);
  if (list.segments.size() != 3) return;
  CHECK_EQ(list.segments[0].sequence, 42);
  CHECK_EQ(list.segments[1].sequence, 43);
  CHECK(list.segments[0].byte_range && list.segments[0].byte_range->start == 50 &&
        list.segments[0].byte_range->end == 149);
  CHECK(list.segments[1].byte_range && list.segments[1].byte_range->start == 150 &&
        list.segments[1].byte_range->end == 239);
  CHECK(!list.segments[2].byte_range);

  constexpr auto base = "https://example.test/list.m3u8";
  CHECK_EQ(ParseM3u8("#EXTM3U\n#EXTINF:1,\nx.ts", base).key_method, "NONE");
  CHECK_EQ(ParseM3u8("#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES\n#EXTINF:1,\nx.ts\n"
                    "#EXT-X-KEY:METHOD=NONE\n", base).key_method, "SAMPLE-AES");
  CHECK_EQ(ParseM3u8("#EXTM3U\n#EXT-X-SESSION-KEY:METHOD=SAMPLE-AES-CTR,URI=\"key\"\n"
                    "#EXT-X-STREAM-INF:BANDWIDTH=1\nx.m3u8", base).key_method, "SAMPLE-AES-CTR");
  CHECK(!ParseM3u8("#EXTM3U\n#EXTINF:1,\n#EXT-X-BYTERANGE:1\nx.ts", base).valid);
  CHECK(!ParseM3u8("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1", base).valid);
  CHECK(!ParseM3u8("#EXTM3U\n#EXTINF:1,\n#EXT-X-BYTERANGE:2@9223372036854775807\nx.ts", base).valid);
  CHECK(!ParseM3u8("plain text", base).valid);
}

TEST(media_buffer_modes_and_whole_asset_fit) {
  const SysMetrics ample{8LL << 30, 8LL << 30, 20LL << 30, 8LL << 30};
  const NetMetrics net{8000, 30, 0, 0, false};
  const MediaInfo media{4000, 1200, 600000000, 0};
  const auto economy = ComputeBudget(Mode::Economy, net, ample, media);
  CHECK(!economy.prefetch);
  CHECK_EQ(economy.l1_bytes, 32LL << 20);
  CHECK_EQ(economy.mse_video_mb, 150);
  CHECK_EQ(economy.mse_audio_mb, 12);
  const auto balanced = ComputeBudget(Mode::Balanced, net, ample, media);
  CHECK(balanced.prefetch);
  CHECK_EQ(balanced.ahead_seconds, 60);
  CHECK_EQ(balanced.ahead_bytes, 30000000);
  CHECK_EQ(balanced.l1_bytes, 64LL << 20);
  const auto extended = ComputeBudget(Mode::Extended, net, ample, media);
  CHECK_EQ(extended.ahead_seconds, 600);
  CHECK_EQ(extended.l1_bytes, 256LL << 20);
  CHECK_EQ(extended.mse_video_mb, 512);
  CHECK_EQ(extended.mse_audio_mb, 64);
  const auto whole = ComputeBudget(Mode::FullVideo, net, ample, media);
  CHECK(whole.prefetch && whole.whole_asset);
  CHECK_EQ(whole.ahead_bytes, media.total_bytes);
  CHECK_EQ(whole.l1_bytes, 256LL << 20);
  CHECK_EQ(whole.mse_video_mb, 1024);
  CHECK_EQ(whole.mse_audio_mb, 128);

  auto limited = ample;
  limited.free_disk_bytes = 2LL << 30;
  auto constrained = ComputeBudget(Mode::FullVideo, net, limited, media);
  CHECK(!constrained.whole_asset && !constrained.prefetch);
  CHECK_EQ(constrained.ahead_bytes, 0);
  CHECK(constrained.reason.find("disk reserve") != std::string::npos);
  limited.free_disk_bytes += media.total_bytes;
  limited.cache_free_bytes = media.total_bytes - 1;
  constrained = ComputeBudget(Mode::FullVideo, net, limited, media);
  CHECK(!constrained.whole_asset && constrained.prefetch);
  CHECK_EQ(constrained.ahead_bytes, media.total_bytes - 1);
  CHECK(constrained.reason.find("cache space") != std::string::npos);
  limited.cache_free_bytes += 1;
  CHECK(ComputeBudget(Mode::FullVideo, net, limited, media).whole_asset);
  CHECK(!ComputeBudget(Mode::FullVideo, net, ample, MediaInfo{}).whole_asset);
}

TEST(media_buffer_adaptive_and_clamps) {
  SysMetrics system{8LL << 30, 8LL << 30, 20LL << 30, 8LL << 30};
  const MediaInfo media{4000, 1200, 600000000, 0};
  const auto fast = ComputeBudget(Mode::Adaptive, {16000, 20, 0, 0, false}, system, media);
  const auto slow = ComputeBudget(Mode::Adaptive, {1000, 300, 5, 5, false}, system, media);
  CHECK(fast.prefetch && slow.prefetch);
  CHECK(slow.ahead_seconds > fast.ahead_seconds);
  CHECK(slow.parallel < fast.parallel);
  CHECK(slow.reason.find("loss") != std::string::npos);
  CHECK(slow.reason.find("RTT") != std::string::npos);
  CHECK(slow.reason.find("parallel requests") != std::string::npos);
  system.free_ram_bytes = 1LL << 30;
  system.free_commit_bytes = 3LL << 30;
  const auto low = ComputeBudget(Mode::Adaptive, {1000, 100, 0, 0, true}, system, media);
  CHECK_EQ(low.l1_bytes, 32LL << 20);
  CHECK_EQ(low.mse_video_mb, 150);
  CHECK_EQ(low.mse_audio_mb, 12);
  CHECK_EQ(low.parallel, 1);
  CHECK(low.ahead_seconds <= 30);
  CHECK(low.reason.find("low RAM") != std::string::npos);
  CHECK(low.reason.find("low commit") != std::string::npos);
  CHECK(low.reason.find("metered or proxy") != std::string::npos);
  for (const auto mode : {Mode::Economy, Mode::Balanced, Mode::Extended, Mode::FullVideo, Mode::Adaptive}) {
    const auto value = ComputeBudget(mode, {-1, -1, -1, 999, false}, {-1, -1, -1, -1},
                                     {std::numeric_limits<double>::infinity(), -1, -1, -1});
    CHECK(value.ahead_seconds >= 0 && value.ahead_bytes >= 0);
    CHECK(value.parallel >= 1 && value.parallel <= 6);
    CHECK(value.l1_bytes >= (16LL << 20));
  }
}

