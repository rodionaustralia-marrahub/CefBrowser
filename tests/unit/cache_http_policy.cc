#include "test.h"
#include "cache/http_policy.h"

#include <limits>

using namespace rb::cache;

TEST(cache_policy_storage_rules) {
  struct Case {
    const char* method;
    int status;
    Headers request, response;
    bool private_mode;
    const char* rejection;
  };
  const Case cases[] = {
      {"GET", 200, {}, {}, true, "private mode"},
      {"HEAD", 200, {}, {}, false, "method"},
      {"get", 200, {}, {}, false, "method"},
      {"GET", 304, {}, {}, false, "status"},
      {"GET", 404, {}, {}, false, "status"},
      {"GET", 200, {{"cache-control", "max-age=50"}, {"CACHE-CONTROL", "No-Store"}}, {}, false, "request"},
      {"GET", 200, {}, {{"Cache-Control", "public, no-store"}}, false, "response"},
      {"GET", 200, {}, {{"set-cookie", ""}}, false, "Set-Cookie"},
      {"GET", 200, {{"AUTHORIZATION", "sample"}}, {}, false, "Authorization"},
      {"GET", 200, {{"AUTHORIZATION", "sample"}}, {{"Cache-Control", "PUBLIC"}}, false, ""},
      {"GET", 200, {}, {{"Vary", "*"}}, false, "Vary: *"},
      {"GET", 200, {}, {{"Vary", "origin"}, {"vary", "User-Agent"}}, false, "unsupported Vary"},
      {"GET", 206, {}, {{"Vary", "Accept-Encoding, origin"}, {"Vary", "range"}}, false, ""},
      {"GET", 200, {}, {{"Cache-Control", "private=\"a,no-store,b\""}}, false, ""},
  };
  for (const auto& test : cases) {
    const auto policy = EvaluatePolicy(test.method, test.status, test.request, test.response, 500, test.private_mode);
    CHECK_EQ(policy.storable, *test.rejection == '\0');
    CHECK_EQ(policy.storable, policy.servable);
    CHECK(policy.reason.find(test.rejection) != std::string::npos);
  }
}

TEST(cache_policy_freshness_and_validators) {
  const Headers dated{{"Date", "Wed, 21 Oct 2015 07:30:00 GMT"},
                      {"Expires", "Wed, 21 Oct 2015 07:32:00 GMT"},
                      {"Last-Modified", "Wed, 21 Oct 2015 07:00:00 GMT"},
                      {"ETag", "\"sample\""}};
  const auto evaluate = [](const Headers& headers, const Headers& request = {}) {
    return EvaluatePolicy("GET", 200, request, headers, 1000, false);
  };
  CHECK_EQ(evaluate({}).expires_at, 1000);
  CHECK_EQ(evaluate({{"ETag", "\"sample\""}}).expires_at, 1000);
  const auto explicit_date = evaluate(dated);
  CHECK_EQ(explicit_date.expires_at, 1120);
  CHECK_EQ(explicit_date.etag, "\"sample\"");
  CHECK_EQ(explicit_date.last_modified, dated[2].second);
  auto with_max_age = dated;
  with_max_age.insert(with_max_age.end(), {{"Cache-Control", "Max-Age=\"30\""}, {"Age", "3"}, {"age", "9"}});
  CHECK_EQ(evaluate(with_max_age).expires_at, 1021);
  CHECK_EQ(evaluate(with_max_age, {{"Cache-Control", "no-cache"}}).expires_at, 1000);
  with_max_age.push_back({"Age", "31"});
  CHECK_EQ(evaluate(with_max_age).expires_at, 1000);
  CHECK_EQ(evaluate({dated[0], dated[2]}).expires_at, 1180);
  CHECK_EQ(evaluate({dated[0], dated[2], {"Expires", "invalid"}}).expires_at, 1180);
  CHECK_EQ(evaluate({dated[0], {"Last-Modified", "Wed, 21 Oct 2009 07:00:00 GMT"}}).expires_at, 87400);
  CHECK_EQ(evaluate({{"Cache-Control", "no-cache, max-age=30"}}).expires_at, 1000);
  CHECK_EQ(evaluate({{"Cache-Control", "must-revalidate, max-age=0"}}).expires_at, 1000);
  CHECK_EQ(evaluate({{"Cache-Control", "must-revalidate, max-age=30"}}).expires_at, 1030);
  CHECK_EQ(evaluate({{"Cache-Control", "immutable, max-age=1"}}).expires_at, 31537000);
  CHECK_EQ(evaluate({{"Cache-Control", "immutable, must-revalidate"}}).expires_at, 31537000);
  CHECK_EQ(evaluate({{"Cache-Control", "max-age=20, max-age=80"}}).expires_at, 1000);
}

TEST(cache_http_mime_and_ranges) {
  CHECK(KindFromMime("Audio/Mp4; x=y", "https://example.test/image.png") == Kind::Audio);
  CHECK(KindFromMime("application/octet-stream", "https://x.test/BOOK.EPUB?download=1#x") == Kind::Document);
  CHECK(KindFromMime("", "https://x.pdf") == Kind::File);
  CHECK(KindFromMime("application/zip", "https://x.test/file.mp4") == Kind::File);
  CHECK(KindFromMime("application/unknown", "https://x.test/film%2Emp4?x=y") == Kind::Video);
  CHECK_EQ(std::string(KindName(Kind::Video)), "Video");
  CHECK_EQ(ExtensionForMime("IMAGE/JPEG"), ".jpg");
  CHECK_EQ(ExtensionForMime("audio/mp4"), ".m4a");
  CHECK_EQ(ExtensionForMime("text/plain; charset=utf-8"), ".txt");
  CHECK(ExtensionForMime("application/octet-stream").empty());

  const auto range = ParseRangeHeader(" BYTES=10-19 ");
  CHECK(range && range->start == 10 && range->end == 19);
  const auto open = ParseRangeHeader("bytes=10-");
  CHECK(open && open->start == 10 && open->end == -1);
  for (const char* bad : {"bytes=-5", "bytes=10-9", "bytes=0-3,8-9", "bytes=+0-6",
                          "bytes=0-9223372036854775808", "items=1-2", "bytes=1- 2", "bytes=-"})
    CHECK(!ParseRangeHeader(bad));
  const auto content = ParseContentRange("bytes 10-19/20");
  CHECK(content && content->start == 10 && content->end == 19 && content->total == 20);
  const auto unknown = ParseContentRange("bytes 0-0/*");
  CHECK(unknown && unknown->total == -1);
  for (const char* bad : {"bytes */20", "bytes 0-20/20", "bytes 1-/20", "bytes 2-1/*", "bytes 1-2/xx"})
    CHECK(!ParseContentRange(bad));
}

