#include "cache/store_internal.h"

#include <algorithm>
#include <tuple>

namespace rb::cache {
using namespace detail;
namespace {

std::wstring LowerForSearch(std::string_view value) {
  if (value.empty()) return {};
  auto wide = Utf8ToWide(value);
  const auto length = static_cast<int>(wide.size());
  const int count = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(), length,
                                  nullptr, 0, nullptr, nullptr, 0);
  if (count <= 0) return Utf8ToWide(ToLower(std::string(value)));
  std::wstring lower(count, L'\0');
  if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(), length,
                     lower.data(), count, nullptr, nullptr, 0)) return wide;
  return lower;
}
bool Contains(const std::string& value, const std::wstring& lower_search) {
  return LowerForSearch(value).find(lower_search) != std::wstring::npos;
}
const std::string& Name(const Entry& entry) {
  return entry.title.empty() ? entry.url : entry.title;
}
bool Less(const Entry& a, const Entry& b, QueryOptions::Sort sort) {
  switch (sort) {
    case QueryOptions::Sort::LastAccess: return a.last_access < b.last_access;
    case QueryOptions::Sort::Created: return a.created < b.created;
    case QueryOptions::Sort::Size: return a.stored_bytes < b.stored_bytes;
    case QueryOptions::Sort::Site: return a.site < b.site;
    case QueryOptions::Sort::Name: return ToLower(Name(a)) < ToLower(Name(b));
  }
  return false;
}
bool Matches(const Entry& entry, const ClearScope& scope) {
  switch (scope.type) {
    case ClearScope::All: return true;
    case ClearScope::Unpinned: return !entry.pinned;
    case ClearScope::Site: return IEquals(entry.site, scope.site);
    case ClearScope::Kind: return entry.kind == scope.kind;
    case ClearScope::OlderThan: return entry.last_access < NowSec() - std::max<int64_t>(0, scope.seconds);
  }
  return false;
}
}  // namespace

std::vector<Entry> CacheStore::Query(const QueryOptions& options) try {
  std::vector<Entry> entries;
  {
    std::lock_guard guard(state_->mutex);
    if (options.sort == QueryOptions::Sort::LastAccess) {
      // Seconds are exposed in Entry, but accesses within one second are ordered precisely.
      entries = state_->EntriesByAccess(options.ascending);
    } else {
      entries = state_->Entries();
    }
  }
  const auto search = LowerForSearch(options.search);
  std::erase_if(entries, [&](const Entry& entry) {
    return (!options.kinds.empty() && !options.kinds.contains(entry.kind)) ||
           (!options.site.empty() && !IEquals(options.site, entry.site)) ||
           (options.complete_only && !entry.complete) || (options.partial_only && entry.complete) ||
           (options.pinned_only && !entry.pinned) ||
           (!search.empty() && !Contains(entry.url, search) && !Contains(entry.title, search) &&
            !Contains(entry.site, search) && !Contains(entry.mime, search));
  });
  if (options.sort != QueryOptions::Sort::LastAccess) {
    std::stable_sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
      return options.ascending ? Less(a, b, options.sort) : Less(b, a, options.sort);
    });
  }
  const auto offset = std::min(entries.size(), static_cast<size_t>(std::max<int64_t>(0, options.offset)));
  entries.erase(entries.begin(), entries.begin() + offset);
  if (options.limit >= 0 && static_cast<size_t>(options.limit) < entries.size())
    entries.resize(static_cast<size_t>(options.limit));
  return entries;
} catch (...) { return {}; }

std::vector<SiteSummary> CacheStore::Sites() try {
  std::lock_guard guard(state_->mutex);
  Statement rows(state_->db, "SELECT site,count(*),sum(stored_bytes) FROM entry GROUP BY site ORDER BY site");
  std::vector<SiteSummary> result;
  while (rows.Step()) result.push_back({rows.Text(0), rows.Int(1), rows.Int(2)});
  return result;
} catch (...) { return {}; }

bool CacheStore::Pin(int64_t id, bool pinned) try {
  std::lock_guard guard(state_->mutex);
  Statement update(state_->db, "UPDATE entry SET pinned=? WHERE id=?");
  update.Bind(1, pinned);
  update.Bind(2, id);
  update.Step();
  return sqlite3_changes(state_->db) != 0;
} catch (...) { return false; }

bool CacheStore::Remove(const std::vector<int64_t>& ids) try {
  std::lock_guard guard(state_->mutex);
  if (std::any_of(ids.begin(), ids.end(), [&](auto id) { return state_->moving.contains(id); })) return false;
  state_->Remove(ids);
  return true;
} catch (...) { return false; }

bool CacheStore::Clear(const ClearScope& scope) try {
  std::lock_guard guard(state_->mutex);
  std::vector<int64_t> ids;
  for (const auto& entry : state_->Entries()) {
    if (!Matches(entry, scope)) continue;
    if (state_->moving.contains(entry.id)) return false;
    ids.push_back(entry.id);
  }
  state_->Remove(ids);
  return true;
} catch (...) { return false; }

rb::cache::Stats CacheStore::Stats() try {
  std::lock_guard guard(state_->mutex);
  rb::cache::Stats stats;
  stats.disk_bytes = state_->DiskBytes();
  Statement totals(state_->db, "SELECT kind,count(*),sum(complete),sum(stored_bytes) FROM entry GROUP BY kind");
  while (totals.Step()) {
    stats.entries += totals.Int(1);
    stats.complete += totals.Int(2);
    stats.logical_bytes += totals.Int(3);
    const auto kind = static_cast<size_t>(totals.Int(0));
    if (kind < stats.per_kind_bytes.size()) stats.per_kind_bytes[kind] = totals.Int(3);
  }
  stats.partial = stats.entries - stats.complete;
  stats.l1_bytes = state_->chunk_bytes;
  stats.l1_items = static_cast<int64_t>(state_->chunks.size());
  stats.l1_hits = state_->hits;
  stats.l1_misses = state_->misses;
  stats.evictions = state_->evictions;
  return stats;
} catch (...) { return {}; }

bool CacheStore::EvictToFit() try {
  std::lock_guard guard(state_->mutex);
  state_->Evict();
  return state_->DiskBytes() <= state_->limits.max_disk_bytes;
} catch (...) { return false; }
void CacheStore::SetLimits(Limits limits) try {
  std::lock_guard guard(state_->mutex);
  state_->limits = NormalizeLimits(limits);
  state_->TrimChunks(state_->limits.l1_bytes);
  state_->Evict();
} catch (...) {}
void CacheStore::SetL1Limit(int64_t bytes) try {
  std::lock_guard guard(state_->mutex);
  state_->limits.l1_bytes = std::max<int64_t>(0, bytes);
  state_->TrimChunks(state_->limits.l1_bytes);
} catch (...) {}

VerifyResult CacheStore::Verify(int64_t id) try {
  std::string expected;
  File file;
  {
    std::lock_guard guard(state_->mutex);
    const auto entry = state_->Lookup("id", id);
    if (!entry) return VerifyResult::NotFound;
    if (!entry->complete || entry->sha256.empty()) return VerifyResult::Incomplete;
    if (state_->moving.contains(id)) return VerifyResult::IoError;
    expected = entry->sha256;
    file = OpenRead(state_->Blob(expected));
  }
  const auto digest = HashFile(file);
  if (!digest) return VerifyResult::IoError;
  if (*digest == expected) return VerifyResult::Ok;
  std::lock_guard guard(state_->mutex);
  const auto current = state_->Lookup("id", id);
  if (current && current->sha256 == expected && !state_->moving.contains(id)) {
    auto indexed = OpenRead(state_->Blob(expected));
    BY_HANDLE_FILE_INFORMATION old_info{}, new_info{};
    if (!indexed || !GetFileInformationByHandle(file.get(), &old_info) ||
        !GetFileInformationByHandle(indexed.get(), &new_info)) return VerifyResult::IoError;
    if (std::tie(old_info.dwVolumeSerialNumber, old_info.nFileIndexHigh, old_info.nFileIndexLow) ==
        std::tie(new_info.dwVolumeSerialNumber, new_info.nFileIndexHigh, new_info.nFileIndexLow))
      state_->Remove({id});
  }
  return VerifyResult::Corrupt;
} catch (...) { return VerifyResult::IoError; }

}  // namespace rb::cache

