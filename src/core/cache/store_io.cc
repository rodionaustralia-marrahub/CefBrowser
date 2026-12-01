#include "cache/store_internal.h"

#include <algorithm>
#include <limits>

namespace rb::cache::detail {

Statement::Statement(sqlite3* db, const char* sql) {
  if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK)
    throw std::runtime_error(sqlite3_errmsg(db));
}
void Statement::Bind(int index, int64_t value) {
  if (sqlite3_bind_int64(stmt_, index, value) != SQLITE_OK)
    throw std::runtime_error("Cannot bind SQLite integer");
}
void Statement::Bind(int index, const std::string& value) {
  if (sqlite3_bind_text64(stmt_, index, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8) != SQLITE_OK)
    throw std::runtime_error("Cannot bind SQLite text");
}
bool Statement::Step() {
  const int result = sqlite3_step(stmt_);
  if (result == SQLITE_ROW) return true;
  if (result == SQLITE_DONE) return false;
  throw std::runtime_error(sqlite3_errmsg(sqlite3_db_handle(stmt_)));
}
std::string Statement::Text(int index) const {
  const auto* text = sqlite3_column_text(stmt_, index);
  if (!text) return {};
  return std::string(reinterpret_cast<const char*>(text), sqlite3_column_bytes(stmt_, index));
}
void Sql(sqlite3* db, const char* sql) {
  if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
    throw std::runtime_error(sqlite3_errmsg(db));
}

File OpenRead(const fs::path& path) {
  if (IsReparsePoint(path)) return File{};
  return File(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
}
bool Write(File& file, const void* data, size_t size) {
  const auto* bytes = static_cast<const char*>(data);
  while (size > 0) {
    const auto count = static_cast<DWORD>(std::min<size_t>(size, 1 << 20));
    DWORD written = 0;
    if (!WriteFile(file.get(), bytes, count, &written, nullptr) || written != count) return false;
    bytes += count;
    size -= count;
  }
  return true;
}
bool ReadAt(File& file, int64_t offset, void* data, DWORD size) {
  LARGE_INTEGER where{};
  where.QuadPart = offset;
  DWORD read = 0;
  return SetFilePointerEx(file.get(), where, nullptr, FILE_BEGIN) &&
         ::ReadFile(file.get(), data, size, &read, nullptr) && read == size;
}
std::optional<std::string> HashFile(File& file) {
  LARGE_INTEGER size{};
  if (!file || !GetFileSizeEx(file.get(), &size)) return {};
  Sha256 hash;
  std::vector<char> buffer(1 << 20);
  for (int64_t offset = 0; offset < size.QuadPart;) {
    const auto count = static_cast<DWORD>(std::min<int64_t>(buffer.size(), size.QuadPart - offset));
    if (!ReadAt(file, offset, buffer.data(), count)) return {};
    hash.Update(buffer.data(), count);
    offset += count;
  }
  return hash.FinalHex();
}
void DeleteFileQuiet(const fs::path& path) noexcept {
  if (path.empty()) return;
  File file(CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  FILE_DISPOSITION_INFO_EX disposition{FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS};
  if (file && SetFileInformationByHandle(file.get(), FileDispositionInfoEx, &disposition, sizeof(disposition)))
    return;
  file.Close();
  DeleteFileW(path.c_str());
}

bool IsReparsePoint(const fs::path& path) noexcept {
  const auto attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

void EnsureCacheDirectory(const fs::path& path) {
  fs::create_directories(path);
  if (IsReparsePoint(path)) throw std::runtime_error("Cache subdirectory is a reparse point");
}

std::vector<ByteRange> MergeCoverage(const std::vector<Part>& parts) {
  std::vector<ByteRange> ranges;
  for (const auto& part : parts) {
    if (part.start == part.end) continue;
    if (ranges.empty() || part.start > ranges.back().end + 1)
      ranges.push_back({part.start, part.end - 1});
    else
      ranges.back().end = std::max(ranges.back().end, part.end - 1);
  }
  return ranges;
}
std::optional<std::vector<Slice>> ReadPlan(const std::vector<Part>& parts, int64_t start, int64_t end) {
  std::vector<Slice> plan;
  for (const auto& part : parts) {
    if (start == end) break;
    if (part.end <= start) continue;
    if (part.start > start) break;
    const auto next = std::min(part.end, end);
    plan.push_back({start, next, part.start, part.file});
    start = next;
  }
  if (start != end) return {};
  return plan;
}

}  // namespace rb::cache::detail

