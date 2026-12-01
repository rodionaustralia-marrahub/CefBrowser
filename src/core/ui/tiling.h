// Window Manager geometry: where N panes go inside an area. Pure, no CEF.
// A new presentation (Tree, Canvas, Kanban, Timeline) is another Mode and a branch in Tile();
// panes, focus, workspaces and persistence do not depend on it.
#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace rb::ui {

struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
  bool operator==(const Rect&) const = default;
};

enum class Mode { Single, Split, Grid, Dwindle, Master };

Mode ModeFromName(std::string_view name);  // unknown -> Single
const char* ModeName(Mode m);
int MaxPanes(Mode m);                      // Single 1, Split 2, others 8

// |ratio| is the share of the main (first) pane, 0.2..0.8; |gap| px between panes.
// Returns min(n, MaxPanes) rectangles that do not overlap and stay inside |area|.
std::vector<Rect> Tile(Mode mode, int n, Rect area, double ratio, int gap);

}  // namespace rb::ui
