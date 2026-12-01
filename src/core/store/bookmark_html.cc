#include "store/bookmark_html.h"

#include "common/util.h"

#include <charconv>
#include <map>
#include <stdexcept>

namespace rb::store::detail {
namespace {

std::string Escape(std::string_view text) {
  std::string result;
  for (char ch : text) {
    switch (ch) {
      case '&': result += "&amp;"; break;
      case '<': result += "&lt;"; break;
      case '>': result += "&gt;"; break;
      case '"': result += "&quot;"; break;
      case '\'': result += "&#39;"; break;
      default: result += ch;
    }
  }
  return result;
}

std::string Entity(std::string_view entity) {
  if (entity == "amp") return "&";
  if (entity == "lt") return "<";
  if (entity == "gt") return ">";
  if (entity == "quot") return "\"";
  if (entity == "apos") return "'";
  if (entity == "nbsp") return "\xC2\xA0";
  if (!entity.starts_with('#')) return {};
  entity.remove_prefix(1);
  const bool hex = entity.starts_with('x') || entity.starts_with('X');
  if (hex) entity.remove_prefix(1);
  if (entity.empty()) return {};
  uint32_t codepoint = 0;
  const auto* end = entity.data() + entity.size();
  const auto [next, error] = std::from_chars(entity.data(), end, codepoint, hex ? 16 : 10);
  if (error != std::errc{} || next != end || !codepoint || codepoint > 0x10FFFF ||
      (codepoint >= 0xD800 && codepoint <= 0xDFFF)) return {};
  if (codepoint <= 0xFFFF) return rb::WideToUtf8(std::wstring(1, static_cast<wchar_t>(codepoint)));
  codepoint -= 0x10000;
  const wchar_t pair[]{static_cast<wchar_t>(0xD800 + (codepoint >> 10)),
                       static_cast<wchar_t>(0xDC00 + (codepoint & 0x3FF))};
  return rb::WideToUtf8(std::wstring_view(pair, 2));
}

std::string Unescape(std::string_view text) {
  std::string result;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '&') {
      const auto end = text.substr(i, 16).find(';');
      if (end != std::string_view::npos) {
        const auto decoded = Entity(text.substr(i + 1, end - 1));
        if (!decoded.empty()) {
          result += decoded;
          i += end;
          continue;
        }
      }
    }
    result += text[i];
  }
  return result;
}

bool Space(char ch) {
  return ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t' || ch == '\f';
}

void SkipSpace(std::string_view& text) {
  while (!text.empty() && Space(text.front())) text.remove_prefix(1);
}

std::string_view Name(std::string_view& text) {
  const auto end = text.find_first_of(" \r\n\t\f=/");
  const auto name = text.substr(0, end);
  text.remove_prefix(name.size());
  return name;
}

struct Attributes {
  std::optional<std::string> url;
  std::optional<int64_t> created;
};

Attributes ReadAttributes(std::string_view tag) {
  Attributes attributes;
  while (!tag.empty()) {
    SkipSpace(tag);
    if (tag.empty() || tag == "/") break;
    const auto name = Name(tag);
    if (name.empty()) throw std::runtime_error("Malformed bookmark HTML attribute");
    SkipSpace(tag);
    if (!tag.starts_with('=')) continue;
    tag.remove_prefix(1);
    SkipSpace(tag);
    if (tag.empty()) throw std::runtime_error("Missing bookmark HTML attribute value");
    const auto quote = tag.front();
    const bool quoted = quote == '"' || quote == '\'';
    if (quoted) tag.remove_prefix(1);
    const auto end = quoted ? tag.find(quote) : tag.find_first_of(" \r\n\t\f");
    if (quoted && end == std::string_view::npos) throw std::runtime_error("Unclosed HTML attribute");
    const auto value = tag.substr(0, end);
    tag.remove_prefix(value.size() + (quoted ? 1 : 0));
    if (rb::IEquals(name, "href")) attributes.url = Unescape(value);
    if (rb::IEquals(name, "add_date") && !value.empty()) {
      int64_t timestamp = 0;
      const auto* last = value.data() + value.size();
      const auto [next, error] = std::from_chars(value.data(), last, timestamp);
      if (error == std::errc{} && next == last) attributes.created = timestamp;
    }
  }
  return attributes;
}

size_t TagEnd(std::string_view html) {
  char quote = 0;
  for (size_t i = 1; i < html.size(); ++i) {
    const auto ch = html[i];
    if (quote) {
      if (ch == quote) quote = 0;
    } else if (ch == '"' || ch == '\'') {
      quote = ch;
    } else if (ch == '>') {
      return i;
    }
  }
  throw std::runtime_error("Unclosed bookmark HTML tag");
}

}  // namespace

std::vector<ImportedBookmark> DecodeBookmarks(std::string_view html) {
  std::vector<ImportedBookmark> entries;
  std::vector<std::optional<size_t>> parents;
  std::optional<size_t> folder;
  bool saw_list = false;
  std::string_view open_entry;
  Attributes attributes;
  std::string title;
  while (!html.empty()) {
    const auto start = html.find('<');
    const auto content = html.substr(0, start);
    if (!open_entry.empty()) title += Unescape(content);
    html.remove_prefix(content.size());
    if (html.empty()) break;
    if (html.starts_with("<!--")) {
      const auto end = html.find("-->", 4);
      if (end == std::string_view::npos) throw std::runtime_error("Unclosed HTML comment");
      html.remove_prefix(end + 3);
      continue;
    }
    const auto end = TagEnd(html);
    auto tag = html.substr(1, end - 1);
    html.remove_prefix(end + 1);
    SkipSpace(tag);
    const bool closing = tag.starts_with('/');
    if (closing) tag.remove_prefix(1);
    const auto name = Name(tag);
    const bool list = rb::IEquals(name, "dl");
    const bool heading = rb::IEquals(name, "h3");
    const bool link = rb::IEquals(name, "a");
    const bool item = rb::IEquals(name, "dt");
    if (!open_entry.empty()) {
      if (closing && rb::IEquals(name, open_entry)) {
        const bool is_folder = open_entry == "h3";
        if (is_folder) folder = entries.size();
        entries.push_back({parents.back(), std::move(title),
                           is_folder ? std::nullopt : std::move(attributes.url), attributes.created});
        open_entry = {};
      } else if (list || heading || link || item) {
        throw std::runtime_error("Unclosed or nested bookmark entry");
      }
      continue;
    }
    if (list) {
      if (closing) {
        if (parents.empty()) throw std::runtime_error("Unexpected end of bookmark list");
        parents.pop_back();
      } else {
        // Some exporters wrap a list in a second DL without a folder heading.
        const auto parent = folder ? folder : (parents.empty() ? std::nullopt : parents.back());
        parents.push_back(parent);
        saw_list = true;
      }
      folder.reset();
    } else if (item && !closing) {
      folder.reset();
    } else if ((heading || link) && !closing && !parents.empty()) {
      folder.reset();
      attributes = ReadAttributes(tag);
      if (link && !attributes.url) throw std::runtime_error("Bookmark link is missing HREF");
      title.clear();
      open_entry = heading ? "h3" : "a";
    }
  }
  if (!saw_list || !parents.empty() || !open_entry.empty()) {
    throw std::runtime_error("Incomplete Netscape bookmark HTML");
  }
  return entries;
}

std::string EncodeBookmarks(const std::vector<BookmarkRow>& rows) {
  std::map<int64_t, std::vector<const BookmarkRow*>> children;
  for (const auto& row : rows) children[row.parent_id].push_back(&row);

  std::string html = "<!DOCTYPE NETSCAPE-Bookmark-file-1>\r\n"
      "<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\r\n"
      "<TITLE>Bookmarks</TITLE>\r\n<H1>Bookmarks</H1>\r\n<DL><p>\r\n";
  struct Level {
    int64_t parent;
    size_t index;
  };
  std::vector<Level> stack{{0, 0}};
  while (!stack.empty()) {
    auto& level = stack.back();
    const auto it = children.find(level.parent);
    if (it == children.end() || level.index == it->second.size()) {
      html += "</DL><p>\r\n";
      stack.pop_back();
      continue;
    }
    const auto& row = *it->second[level.index++];
    const auto date = " ADD_DATE=\"" + std::to_string(row.created) + "\">";
    if (row.is_folder) {
      html += "<DT><H3" + date + Escape(row.title) + "</H3>\r\n<DL><p>\r\n";
      stack.push_back({row.id, 0});
    } else {
      html += "<DT><A HREF=\"" + Escape(row.url) + "\"" + date + Escape(row.title) + "</A>\r\n";
    }
  }
  return html;
}

}  // namespace rb::store::detail
