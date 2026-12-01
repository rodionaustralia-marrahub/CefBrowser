#include "ui/tiling.h"

#include <algorithm>
#include <cmath>

namespace rb::ui {
namespace {

// Splits |a| in two along its longer (or the forced) axis; the first part gets |share|.
void Cut(Rect a, double share, int gap, bool horizontal, Rect* first, Rect* second) {
  if (horizontal) {
    int w = std::clamp(static_cast<int>(std::lround((a.w - gap) * share)), 0, (std::max)(0, a.w - gap));
    *first = {a.x, a.y, w, a.h};
    *second = {a.x + w + gap, a.y, (std::max)(0, a.w - gap - w), a.h};
  } else {
    int h = std::clamp(static_cast<int>(std::lround((a.h - gap) * share)), 0, (std::max)(0, a.h - gap));
    *first = {a.x, a.y, a.w, h};
    *second = {a.x, a.y + h + gap, a.w, (std::max)(0, a.h - gap - h)};
  }
}

// |n| equal parts of |a| stacked along one axis.
void Stack(Rect a, int n, int gap, bool horizontal, std::vector<Rect>* out) {
  for (int i = 0; i < n; ++i) {
    Rect first, rest;
    if (i == n - 1) {
      out->push_back(a);
      break;
    }
    Cut(a, 1.0 / (n - i), gap, horizontal, &first, &rest);
    out->push_back(first);
    a = rest;
  }
}

}  // namespace

Mode ModeFromName(std::string_view n) {
  if (n == "split") return Mode::Split;
  if (n == "grid") return Mode::Grid;
  if (n == "dwindle") return Mode::Dwindle;
  if (n == "master") return Mode::Master;
  return Mode::Single;
}

const char* ModeName(Mode m) {
  switch (m) {
    case Mode::Split: return "split";
    case Mode::Grid: return "grid";
    case Mode::Dwindle: return "dwindle";
    case Mode::Master: return "master";
    default: return "single";
  }
}

int MaxPanes(Mode m) { return m == Mode::Single ? 1 : m == Mode::Split ? 2 : 8; }

std::vector<Rect> Tile(Mode mode, int n, Rect area, double ratio, int gap) {
  std::vector<Rect> out;
  n = std::clamp(n, 0, MaxPanes(mode));
  if (n == 0 || area.w <= 0 || area.h <= 0) return out;
  ratio = std::clamp(ratio, 0.2, 0.8);
  gap = std::clamp(gap, 0, 24);
  if (n == 1) return {area};
  Rect a, b;
  switch (mode) {
    case Mode::Single:
      return {area};
    case Mode::Split:
      Cut(area, ratio, gap, true, &a, &b);
      return {a, b};
    case Mode::Master:  // main pane on the left, the rest stacked on the right
      Cut(area, ratio, gap, true, &a, &b);
      out.push_back(a);
      Stack(b, n - 1, gap, false, &out);
      return out;
    case Mode::Dwindle: {  // each new pane halves the remaining space, alternating the axis
      Rect rest = area;
      bool horizontal = true;
      for (int i = 0; i < n - 1; ++i) {
        Cut(rest, i == 0 ? ratio : 0.5, gap, horizontal, &a, &rest);
        out.push_back(a);
        horizontal = !horizontal;
      }
      out.push_back(rest);
      return out;
    }
    case Mode::Grid: {
      int cols = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(n))));
      int rows = (n + cols - 1) / cols;
      std::vector<Rect> row_rects;
      Stack(area, rows, gap, false, &row_rects);
      for (int r = 0, left = n; r < rows; ++r) {
        int in_row = (std::min)(cols, left);
        Stack(row_rects[r], in_row, gap, true, &out);  // a short last row is stretched
        left -= in_row;
      }
      return out;
    }
  }
  return {area};
}

}  // namespace rb::ui
