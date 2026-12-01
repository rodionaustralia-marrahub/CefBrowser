#include "test.h"
#include "ui/tiling.h"

#include <algorithm>
#include <string>

using namespace rb::ui;

namespace {
bool Inside(const Rect& r, const Rect& a) { return r.x >= a.x && r.y >= a.y && r.x + r.w <= a.x + a.w && r.y + r.h <= a.y + a.h; }
bool Overlap(const Rect& a, const Rect& b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }
}

TEST(ui_tiling_panes_fit_and_never_overlap) {
  const Rect area{10, 90, 1340, 760};
  for (Mode m : {Mode::Single, Mode::Split, Mode::Grid, Mode::Dwindle, Mode::Master}) {
    for (int n = 0; n <= 10; ++n) {
      for (int gap : {0, 6, 24}) {
        auto t = Tile(m, n, area, 0.6, gap);
        CHECK_EQ(static_cast<int>(t.size()), (std::min)(n, MaxPanes(m)));
        long long covered = 0;
        for (size_t i = 0; i < t.size(); ++i) {
          CHECK(Inside(t[i], area));
          CHECK(t[i].w > 0 && t[i].h > 0);
          covered += 1LL * t[i].w * t[i].h;
          for (size_t j = i + 1; j < t.size(); ++j) CHECK(!Overlap(t[i], t[j]));
        }
        if (!t.empty() && gap == 0) CHECK_EQ(covered, 1LL * area.w * area.h);  // no holes without gaps
      }
    }
  }
}

TEST(ui_tiling_shapes) {
  const Rect area{0, 0, 1000, 600};
  auto split = Tile(Mode::Split, 2, area, 0.7, 0);
  CHECK_EQ(split[0].w, 700);
  CHECK_EQ(split[1].x, 700);
  auto master = Tile(Mode::Master, 3, area, 0.5, 0);
  CHECK_EQ(master[0].h, 600);
  CHECK_EQ(master[1].x, 500);
  CHECK_EQ(master[1].h, 300);
  CHECK_EQ(master[2].y, 300);
  auto dw = Tile(Mode::Dwindle, 4, area, 0.5, 0);  // left full height, top right, two below side by side
  CHECK_EQ(dw[0].h, 600);
  CHECK_EQ(dw[1].y, 0);
  CHECK_EQ(dw[2].y, 300);
  CHECK_EQ(dw[3].y, 300);
  CHECK(dw[3].x > dw[2].x);
  auto grid = Tile(Mode::Grid, 4, area, 0.5, 0);
  CHECK_EQ(grid[0].w, 500);
  CHECK_EQ(grid[3].x, 500);
  CHECK_EQ(grid[3].y, 300);
  CHECK(Tile(Mode::Split, 2, area, 5.0, 0)[0].w == 800);  // ratio is clamped
  CHECK(ModeFromName("nonsense") == Mode::Single);
  CHECK(std::string(ModeName(ModeFromName("dwindle"))) == "dwindle");
}
