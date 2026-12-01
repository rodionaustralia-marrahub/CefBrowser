#pragma once

#include "store/db.h"

namespace rb::store::detail {

struct ImportedBookmark {
  std::optional<size_t> parent;
  std::string title;
  std::optional<std::string> url;
  std::optional<int64_t> created;
};

std::vector<ImportedBookmark> DecodeBookmarks(std::string_view html);
std::string EncodeBookmarks(const std::vector<BookmarkRow>& rows);

}  // namespace rb::store::detail
