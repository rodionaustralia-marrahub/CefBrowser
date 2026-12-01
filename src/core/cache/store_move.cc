#include "cache/store_internal.h"

#include <algorithm>

namespace rb::cache {
using namespace detail;
namespace {

std::string FileName(const Entry& entry) {
  std::string plain;
  std::string extended;
  for (const auto& [field, value] : entry.headers) {
    if (!IEquals(field, "Content-Disposition")) continue;
    std::string_view rest(value);
    while (true) {
      const auto semicolon = rest.find(';');
      if (semicolon == rest.npos) break;
      rest.remove_prefix(semicolon + 1);
      const auto eq = rest.find('=');
      if (eq == rest.npos) break;
      if (rest.find(';') < eq) continue;
      const auto name = ToLower(Trim(rest.substr(0, eq)));
      rest.remove_prefix(eq + 1);
      rest.remove_prefix(std::min(rest.find_first_not_of(" \t"), rest.size()));
      std::string argument;
      if (StartsWith(rest, "\"")) {
        rest.remove_prefix(1);
        size_t close = 0;
        for (; close < rest.size() && rest[close] != '"'; ++close) {
          if (rest[close] == '\\' && close + 1 < rest.size()) ++close;
          argument += rest[close];
        }
        if (close == rest.size()) break;
        rest.remove_prefix(close + 1);
      } else {
        const auto end = rest.find(';');
        argument = Trim(rest.substr(0, end));
        rest.remove_prefix(std::min(end, rest.size()));
      }
      if (name == "filename" && plain.empty()) plain = argument;
      if (name == "filename*" && extended.empty()) {
        const auto charset = argument.find('\'');
        const auto language = charset == argument.npos ? argument.npos : argument.find('\'', charset + 1);
        if (language != argument.npos && IEquals(std::string_view(argument).substr(0, charset), "UTF-8"))
          extended = UrlDecode(std::string_view(argument).substr(language + 1));
      }
    }
  }
  auto name = extended.empty() ? plain : extended;
  if (name.empty()) {
    std::string_view path(entry.url);
    path = path.substr(0, path.find_first_of("?#"));
    const auto scheme = path.find("://");
    if (scheme != path.npos) {
      const auto start = path.find('/', scheme + 3);
      path = start == path.npos ? std::string_view() : path.substr(start);
    }
    const auto slash = path.rfind('/');
    name = UrlDecode(path.substr(slash == path.npos ? 0 : slash + 1));
  }
  const bool generated = name.empty();
  if (generated) name = entry.site + "-" + std::to_string(entry.id);
  name = SanitizeFileName(name);
  if (generated || fs::path(Utf8ToWide(name)).extension().empty()) name += ExtensionForMime(entry.mime);
  return name;
}

bool Inside(const fs::path& path, const fs::path& dir) {
  const auto canonical_dir = fs::canonical(dir);
  const auto canonical_path = fs::weakly_canonical(fs::absolute(path));
  auto next = canonical_path.begin();
  for (const auto& component : canonical_dir) {
    if (next == canonical_path.end() ||
        CompareStringOrdinal(next->c_str(), -1, component.c_str(), -1, TRUE) != CSTR_EQUAL)
      return false;
    ++next;
  }
  return true;
}

bool Exists(const fs::path& path) {
  if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
  const auto error = GetLastError();
  if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
  throw std::runtime_error("Cannot inspect destination");
}

bool DifferentVolume(const File& source, const fs::path& directory) {
  const File dest(CreateFileW(directory.c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  BY_HANDLE_FILE_INFORMATION source_info{}, dest_info{};
  return dest && GetFileInformationByHandle(source.get(), &source_info) &&
         GetFileInformationByHandle(dest.get(), &dest_info) &&
         source_info.dwVolumeSerialNumber != dest_info.dwVolumeSerialNumber;
}

bool CopyRange(File& source, File& output, int64_t start, int64_t length,
               std::vector<char>& buffer) {
  while (length > 0) {
    const auto size = static_cast<DWORD>(std::min<int64_t>(length, buffer.size()));
    if (!ReadAt(source, start, buffer.data(), size) || !Write(output, buffer.data(), size)) return false;
    length -= size;
    start += size;
  }
  return true;
}

struct Placement {
  fs::path final, partial, original;
  std::vector<std::pair<fs::path, fs::path>> staged_sources;
  size_t staged = 0;
  bool owns_partial = false, owns_final = false, committed = false;

  ~Placement() {
    if (committed) {
      for (const auto& paths : staged_sources) DeleteFileQuiet(paths.second);
    } else {
      Rollback();
    }
    if (owns_partial) DeleteFileQuiet(partial);
  }

  bool Rollback() noexcept {
    bool restored = true;
    while (staged > 0) {
      const auto& [source, temporary] = staged_sources[--staged];
      if (!MoveFileExW(temporary.c_str(), source.c_str(), MOVEFILE_WRITE_THROUGH)) restored = false;
    }
    if (owns_final) {
      if (!original.empty()) {
        restored = MoveFileExW(final.c_str(), original.c_str(), MOVEFILE_WRITE_THROUGH) != 0 && restored;
      } else if (restored) {
        restored = DeleteFileW(final.c_str()) != 0;
      }
      // If external interference prevents restoration, preserve the verified output.
      owns_final = false;
    }
    return restored;
  }
};

bool Assemble(File& output, File& blob, const Entry& entry, const std::vector<Part>& parts) {
  std::vector<char> buffer(1 << 20);
  if (blob) {
    if (!CopyRange(blob, output, 0, entry.total_size, buffer)) return false;
  } else {
    const auto plan = ReadPlan(parts, 0, entry.total_size);
    if (!plan) return false;
    for (const auto& slice : *plan) {
      auto input = OpenRead(slice.path);
      if (!input || !CopyRange(input, output, slice.start - slice.file_start,
                               slice.end - slice.start, buffer)) return false;
    }
  }
  LARGE_INTEGER size{};
  return GetFileSizeEx(output.get(), &size) && size.QuadPart == entry.total_size &&
         FlushFileBuffers(output.get());
}

}  // namespace

std::vector<MoveResult> CacheStore::MoveOut(const std::vector<int64_t>& ids, const fs::path& dest_dir) try {
  std::vector<MoveResult> results;
  results.reserve(ids.size());
  for (const auto id : ids) {
    MoveResult result;
    result.id = id;
    struct Reservation {
      State& state;
      std::vector<int64_t> ids{};
      std::string hash;
      bool active = false;
      ~Reservation() {
        if (!active) return;
        std::lock_guard guard(state.mutex);
        for (const auto id : ids) state.moving.erase(id);
        if (!hash.empty()) state.moving_hashes.erase(hash);
      }
    } reservation{*state_, {}, {}, false};

    const auto move_one = [&]() -> MoveResult {
      Entry entry;
      std::vector<Part> parts;
      {
        std::lock_guard guard(state_->mutex);
        const auto found = state_->Lookup("id", id);
        if (!found) return {id, MoveResult::NotFound, {}, "Entry not found", {}};
        entry = *found;
        if (!entry.complete) return {id, MoveResult::Incomplete, {}, "Entry is incomplete", {}};
        reservation.ids.push_back(id);
        if (!entry.sha256.empty()) {
          Statement aliases(state_->db, "SELECT id FROM entry WHERE sha256=? AND id<>? ORDER BY id");
          aliases.Bind(1, entry.sha256);
          aliases.Bind(2, id);
          while (aliases.Step()) reservation.ids.push_back(aliases.Int(0));
        }
        for (const auto alias : reservation.ids) {
          const auto item = state_->Lookup("id", alias);
          if (item && state_->Busy(*item))
            return {id, MoveResult::Busy, {}, "Entry or shared blob is in use", {}};
        }
        parts = state_->Parts(entry);
        reservation.hash = entry.sha256;
        reservation.active = true;
        state_->moving.insert(reservation.ids.begin(), reservation.ids.end());
        if (!reservation.hash.empty()) state_->moving_hashes.insert(reservation.hash);
      }

      const fs::path name(Utf8ToWide(FileName(entry)));
      if (dest_dir.empty() || Inside(dest_dir, state_->dir))
        throw std::runtime_error("Destination must be outside the cache directory");

      File blob;
      fs::path blob_path;
      if (!entry.sha256.empty()) {
        blob_path = state_->Blob(entry.sha256);
        blob = OpenRead(blob_path);
        const auto hash = HashFile(blob);
        if (!hash) throw std::runtime_error("Cannot read cache blob for integrity verification");
        if (*hash != entry.sha256) {
          std::lock_guard guard(state_->mutex);
          state_->Remove({id});
          return {id, MoveResult::IntegrityFailed, {}, "Cache blob checksum mismatch", {}};
        }
      }

      fs::create_directories(dest_dir);
      bool copy = !blob || DifferentVolume(blob, dest_dir);
      for (uint64_t suffix = 1;; ++suffix) {
        Placement placement;
        placement.final = dest_dir / name;
        if (suffix > 1)
          placement.final = dest_dir / (name.stem().native() + L" (" + std::to_wstring(suffix) +
                                       L")" + name.extension().native());
        if (Exists(placement.final)) continue;

        if (!copy) {
          placement.original = blob_path;
          if (MoveFileExW(blob_path.c_str(), placement.final.c_str(), MOVEFILE_WRITE_THROUGH)) {
            placement.owns_final = true;
          } else {
            const auto error = GetLastError();
            if (error == ERROR_NOT_SAME_DEVICE) {
              copy = true;
              placement.original.clear();
            } else if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS || Exists(placement.final)) {
              continue;
            } else {
              throw std::runtime_error("Cannot rename cache blob to destination");
            }
          }
        }

        if (copy) {
          placement.partial = dest_dir / (L"." + placement.final.filename().native() + L".rbpart");
          File output(CreateFileW(placement.partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr));
          if (!output) {
            if (Exists(placement.partial)) continue;
            throw std::runtime_error("Cannot create partial destination file");
          }
          placement.owns_partial = true;
          if (!Assemble(output, blob, entry, parts))
            throw std::runtime_error("Cannot write, size-check, or flush the destination copy");
          output.Close();
          if (blob) {
            auto copied = OpenRead(placement.partial);
            const auto digest = HashFile(copied);
            if (!digest) throw std::runtime_error("Cannot verify destination copy");
            if (*digest != entry.sha256)
              return {id, MoveResult::IntegrityFailed, {}, "Destination copy checksum mismatch", {}};
          }
          if (!MoveFileExW(placement.partial.c_str(), placement.final.c_str(), MOVEFILE_WRITE_THROUGH)) {
            const auto error = GetLastError();
            if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS || Exists(placement.final)) continue;
            throw std::runtime_error("Cannot finalize destination copy");
          }
          placement.owns_partial = false;
          placement.owns_final = true;
          for (size_t i = 0; i < parts.size(); ++i)
            placement.staged_sources.emplace_back(parts[i].file, state_->dir / L"tmp" /
                (L"move-" + std::to_wstring(id) + L"-" + std::to_wstring(i)));
        }

        try {
          MoveResult success{id, MoveResult::Moved, placement.final, {},
                             {reservation.ids.begin() + 1, reservation.ids.end()}};
          std::lock_guard guard(state_->mutex);
          Transaction transaction(state_->db);
          RemovedFiles removed;
          state_->DeleteRows(reservation.ids, removed);
          for (const auto& [source, temporary] : placement.staged_sources) {
            if (!MoveFileExW(source.c_str(), temporary.c_str(), MOVEFILE_WRITE_THROUGH))
              throw std::runtime_error("Cannot release cache source");
            ++placement.staged;
          }
          transaction.Commit();
          placement.committed = true;
          for (const auto removed_id : removed.ids) state_->DropChunks(removed_id);
          return success;
        } catch (...) {
          if (!placement.Rollback()) {
            return {id, MoveResult::IoError, placement.final,
                    "Could not restore the cache or remove the destination during rollback", {}};
          }
          throw;
        }
      }
    };

    try {
      result = move_one();
    } catch (const std::exception& error) {
      result.message = error.what();
    } catch (...) {
      result.message = "Cache move failed";
    }
    results.push_back(std::move(result));
  }
  return results;
} catch (...) { return {}; }

}  // namespace rb::cache

