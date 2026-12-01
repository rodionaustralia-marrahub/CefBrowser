# Brief C — Adaptive Memory Manager policy, system metrics, profile data store, settings

Read `docs/briefs/COMMON.md` first. Your directories: `src/core/mem/`, `src/core/store/`,
tests `tests/unit/mem_*.cc`, `tests/unit/store_*.cc`. BUILD = `build\codex-c`, AREAS = `mem;store`.

## 1. `mem/metrics.h` — real measurements (no working-set tricks anywhere)
- `struct ProcSample { uint32_t pid; int64_t private_bytes; int64_t working_set; double cpu_pct; int64_t gpu_dedicated_bytes; int64_t gpu_shared_bytes; bool alive; }`
- `class ProcSampler` (not thread safe): `ProcSample Sample(uint32_t pid)` — PrivateUsage and WorkingSetSize
  from `GetProcessMemoryInfo` (PROCESS_MEMORY_COUNTERS_EX), CPU % of one core-normalised machine
  (delta of kernel+user time between consecutive calls for that pid / wall delta / logical CPU count),
  GPU bytes from PDH counters `\GPU Process Memory(pid_<pid>*)\Dedicated Usage` and `\Shared Usage`
  (wildcard expanded once per `RefreshGpu()` call for all pids; if PDH is unavailable report -1, never invent).
- `struct SysSample { int64_t total_phys, avail_phys, commit_total, commit_limit, commit_free; int memory_load_pct; double cpu_pct; }`
  `SysSample SampleSystem()` (GlobalMemoryStatusEx + GetPerformanceInfo + GetSystemTimes delta).
- `int64_t DiskFreeBytes(const std::filesystem::path&)`.
The code must contain no call to EmptyWorkingSet / SetProcessWorkingSetSize* / K32EmptyWorkingSet — add a
test that greps your own sources under `src/core/mem` for those identifiers and fails if present.

## 2. `mem/policy.h` — pure, deterministic tab lifecycle policy
```
enum class TabState { Active, Background, Frozen, Discarded, Protected, Media };
struct TabFacts {            // gathered by the browser for one tab
  int64_t id; bool is_active /*visible in a window*/; bool loaded /*has a live renderer*/; bool frozen;
  bool pinned_protected /*user said "never unload"*/; bool audible; bool playing_media; bool capturing /*camera/mic/screen*/;
  bool webrtc; bool downloading; bool dirty_form; bool devtools_open; bool internal_page;
  int64_t last_active_ms; int64_t private_bytes; double cpu_pct; int64_t gpu_bytes;
};
struct Pressure { int64_t avail_phys, commit_free, total_phys; int memory_load_pct; };
struct PolicyConfig { bool enabled = true; int freeze_after_sec = 120; int discard_after_sec = 1800;
  int64_t low_avail_phys = 1500LL<<20; int64_t critical_avail_phys = 700LL<<20;
  int64_t low_commit_free = 4LL<<30; int64_t critical_commit_free = 2LL<<30;
  int max_loaded_tabs = 0 /*0 = unlimited*/; bool freeze_enabled = true; bool discard_enabled = true; };
enum class Action { None, Freeze, Unfreeze, Discard };
struct Decision { int64_t tab_id; TabState state /*classification now*/; Action action; std::string reason; };
std::vector<Decision> Evaluate(const std::vector<TabFacts>&, const Pressure&, const PolicyConfig&, int64_t now_ms);
enum class PressureLevel { Normal, Low, Critical }; PressureLevel Classify(const Pressure&, const PolicyConfig&);
const char* StateName(TabState); const char* ActionName(Action);
```
Rules:
- classification: visible → Active. Not visible and (audible | playing_media) → Media. Not visible and
  (pinned_protected | capturing | webrtc | downloading | dirty_form | devtools_open) → Protected.
  Otherwise Discarded if !loaded, Frozen if frozen, else Background.
- Active, Media and Protected tabs are NEVER frozen or discarded, at any pressure level. A frozen tab that
  becomes Active/Media/Protected gets `Unfreeze`.
- Normal pressure: Background idle ≥ freeze_after_sec → Freeze; Background/Frozen idle ≥ discard_after_sec →
  Discard (internal pages are cheap: freeze but only discard under pressure).
- Low pressure: freeze every Background tab immediately; discard eligible tabs in order of
  (private_bytes + gpu_bytes) descending weighted by idle time until the *estimated* reclaimed bytes bring
  avail_phys back above low_avail_phys (and commit_free above low_commit_free). Estimation uses the tab's own
  private_bytes — state that in `reason`.
- Critical pressure: discard ALL eligible tabs (Background and Frozen), most expensive first.
- `max_loaded_tabs` > 0: discard least-recently-active eligible tabs beyond the cap.
- at most one action per tab per evaluation; `reason` is human readable and names the rule and the numbers.
- `enabled == false` → classification only, all actions None (used to measure the baseline).
Property tests: for random fact sets (seeded PRNG, ≥ 2000 cases) no Active/Media/Protected tab ever gets
Freeze/Discard; decisions are deterministic; discarding stops once the target is met under Low pressure;
Critical discards every eligible tab.

## 3. `store/db.h` — one SQLite database per profile (`profile.sqlite`, WAL, schema version table + migrations)
`class ProfileDb` (internally synchronised with a mutex; all methods blocking, called from a worker thread):
- history: `AddVisit(url, title, ts)` (one row per URL with visit_count/last_visit + a visits table),
  `UpdateTitle(url, title)`, `QueryHistory(text, limit, offset)` newest first, `DeleteHistoryUrl`,
  `ClearHistory(since_ts)`, `Suggest(prefix_or_substring, limit)` → ranked by frecency
  (visit_count and recency; URL-prefix matches before title matches; bookmarks boosted).
- bookmarks: folders + items (`id, parent_id, title, url, position, created`), `AddBookmark`, `AddFolder`,
  `UpdateBookmark`, `MoveBookmark(id, new_parent, position)` (reorders siblings), `RemoveBookmark`
  (recursive for folders), `ListChildren(parent)`, `IsBookmarked(url)`, `ExportBookmarksHtml()` /
  `ImportBookmarksHtml(html)` (Netscape bookmark file format, nested folders).
- downloads: `UpsertDownload(DownloadRow{ id /*uint32 from the browser*/, url, path, mime, total, received,
  state{in_progress, paused, complete, cancelled, interrupted}, started, ended, error })`, `ListDownloads`,
  `RemoveDownload`, `ClearFinishedDownloads`. On open, rows left `in_progress` become `interrupted`.
- session: `SaveSession(SessionSnapshot)` / `LoadSession()` — windows → tabs (`url, title, favicon_url,
  pinned, protected_, last_active_ms, scroll_y, history: vector<{url,title}> + current index`), active tab
  index, tab layout mode. Saving replaces atomically inside one transaction. `LoadSession` after a crash returns
  the last saved snapshot. Private tabs are never passed in (the caller filters) — but add an explicit
  `is_private` field that `SaveSession` asserts/refuses (returns false and saves nothing if any tab has it).
- key/value: `SetKv(key, value)`, `GetKv(key)` for small module state.
Everything parameterised (no SQL built from user text); `LIKE` patterns escaped.

## 4. `store/settings.h` — the single settings system
`class Settings`: JSON file, typed access by dotted path with defaults declared in ONE table in the .cc
(`Get<T>(path)`, `Set(path, value, &err)` validating type/range/enum against the table, unknown paths
rejected), atomic save (use `rb::WriteFileAtomic`), observers (`Subscribe(prefix, callback)` → token,
`Unsubscribe`), `nlohmann::json Dump()` (all effective values + metadata {type, default, min, max, enum,
description} for the settings UI), tolerant load (corrupt file → defaults + the bad file renamed to
`settings.json.bad`, never a crash). Thread safe. Initial table (the integrator will extend it):
```
ui.theme               enum  system|light|dark        default system
ui.accent              string (#rrggbb)               default #3d7eff
ui.tab_layout          enum  horizontal|vertical      default horizontal
ui.restore_session     bool                           default true
ui.homepage            string                         default about:home
ui.search_template     string (must contain %s)       default https://duckduckgo.com/?q=%s
mem.enabled            bool   true
mem.freeze_after_sec   int    10..86400   default 120
mem.discard_after_sec  int    30..604800  default 1800
mem.max_loaded_tabs    int    0..500      default 0
mem.freeze_enabled     bool   true
mem.discard_enabled    bool   true
cache.enabled          bool   true
cache.max_disk_mb      int    256..1048576 default 8192
cache.max_entry_mb     int    1..65536     default 4096
cache.l1_mb            int    16..4096     default 128
media.buffer_mode      enum  economy|balanced|extended|full|adaptive   default adaptive
media.prefetch         bool   true
net.mode               enum  direct|proxy|dpi          default direct
net.active_profile     string ""
net.active_strategy    string ""
net.dns.mode           enum  system|doh                default system
net.dns.provider       string ""
net.dns.custom_template string ""
net.dns.config_id      string ""
net.auto_recover       bool   true
net.probe_targets      string (comma separated https URLs) default https://www.gstatic.com/generate_204,https://cp.cloudflare.com/generate_204
update.manifest_url    string ""      (empty = updates never contact any server)
update.auto_check      bool   false
privacy.do_not_track   bool   false
downloads.dir          string ""
downloads.ask_where    bool   false
```

## Tests you must write (minimum)
policy: every rule and the property tests above; metrics: sampling the current process returns sane non-zero
private bytes, a dead pid reports alive=false, SampleSystem totals are consistent, the no-working-set-trim
grep; db: each API, frecency ordering, LIKE escaping (`%`, `_` in user text), bookmark move/reorder/recursive
delete, HTML export→import round trip, downloads recovery on reopen, session round trip incl. unicode titles
and the private-tab refusal, migration from an empty file, reopen persistence; settings: defaults, validation
failures (type, range, enum, unknown key, missing %s), observers fire once per change with prefix filtering,
corrupt file recovery, Dump metadata.
