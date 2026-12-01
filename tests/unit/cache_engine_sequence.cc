// Mirrors how the browser's cache engine drives the store: several writers open at once on one
// thread, shared-buffer appends, lookups from another thread while writers are open.
#include "test.h"

#include <atomic>
#include <thread>

#include "cache/cache_store.h"
#include "common/util.h"

using namespace rb::cache;

static WriteRequest Req(const std::string& url, const std::string& mime, int64_t total) {
  WriteRequest w;
  w.url = url;
  w.mime = mime;
  w.page_url = "http://127.0.0.1:8765/gallery";
  w.policy.storable = w.policy.servable = true;
  w.policy.expires_at = rb::NowSec() + 3600;
  w.total_size = total;
  w.headers = {{"Content-Type", mime}, {"Cache-Control", "public, max-age=3600"}};
  return w;
}

TEST(cache_engine_interleaved_writers_and_lookups) {
  auto store = CacheStore::Open(rbtest::TempDir("cache_engine_sequence"), Limits{});
  CHECK(store != nullptr);
  auto page = std::make_shared<const std::string>(std::string(900, 'h'));
  auto png = std::make_shared<const std::string>(std::string(32436, 'p'));

  auto a = store->BeginWrite(Req("http://t/gallery", "application/pdf", -1));
  CHECK(a != nullptr);
  CHECK(a->Append(page));
  auto b = store->BeginWrite(Req("http://t/img/1.png", "image/png", 32436));
  CHECK(b != nullptr);
  CHECK(b->Append(png));

  // The network thread keeps asking the index while writers are open.
  std::atomic<bool> done{false};
  std::thread lookups([&] {
    for (int i = 0; i < 200; ++i) store->Find("http://t/img/" + std::to_string(i) + ".png");
    done = true;
  });
  CHECK(a->Commit());
  CHECK(b->Commit());
  for (int i = 0; i < 300 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(done.load());
  if (!done) std::terminate();  // a hung lookup thread means a deadlock: fail loudly instead of hanging the suite
  lookups.join();

  auto e = store->Find("http://t/img/1.png");
  CHECK(e.has_value());
  if (e) {
    CHECK(e->complete);
    CHECK_EQ(e->total_size, int64_t{32436});
  }
}
