#include "window.h"

#include <algorithm>

#include "common/util.h"
#include "include/cef_app.h"
#include "include/views/cef_fill_layout.h"
#include "store/db.h"
#include "store/settings.h"

namespace rbapp {

namespace {

const int kTopHorizontal = 84;  // tab strip + toolbar
const int kTopVertical = 46;    // toolbar only
const int kSideWidth = 252;
const int kPaneHeader = 26;     // drawn by the shell above every pane in tiling modes
const cef_color_t kChromeBg = CefColorSetARGB(255, 24, 26, 31);

// Fixed-size shell views: BoxLayout asks for the preferred size.
class UiViewDelegate : public CefBrowserViewDelegate {
 public:
  UiViewDelegate(Window* w, bool top) : w_(w), top_(top) {}
  CefSize GetPreferredSize(CefRefPtr<CefView>) override {
    // Both dimensions must be non-zero: CEF ignores an "empty" size and the view would take all the space.
    return top_ ? CefSize(200, w_->vertical() ? kTopVertical : kTopHorizontal) : CefSize(kSideWidth, 200);
  }
  cef_runtime_style_t GetBrowserRuntimeStyle() override { return CEF_RUNTIME_STYLE_ALLOY; }

 private:
  Window* w_;
  bool top_;
  IMPLEMENT_REFCOUNTING(UiViewDelegate);
};

class TabViewDelegate : public CefBrowserViewDelegate {
 public:
  cef_runtime_style_t GetBrowserRuntimeStyle() override { return CEF_RUNTIME_STYLE_ALLOY; }
  CefRefPtr<CefBrowserViewDelegate> GetDelegateForPopupBrowserView(CefRefPtr<CefBrowserView>, const CefBrowserSettings&,
                                                                   CefRefPtr<CefClient>, bool) override {
    return this;
  }
  // window.open / target=_blank keeps its opener relationship: the popup view becomes a tab.
  bool OnPopupBrowserViewCreated(CefRefPtr<CefBrowserView> opener_view, CefRefPtr<CefBrowserView> popup_view, bool is_devtools) override {
    if (is_devtools) return false;  // DevTools gets its own default window
    Tab* opener = opener_view->GetBrowser() ? Core::Get()->tabs().ByBrowser(opener_view->GetBrowser()) : nullptr;
    Core::Get()->tabs().AdoptPopup(popup_view, opener ? opener->id : 0);
    return true;
  }
  IMPLEMENT_REFCOUNTING(TabViewDelegate);
};

class RootDelegate : public CefPanelDelegate {
 public:
  explicit RootDelegate(Window* w) : w_(w) {}
  void OnLayoutChanged(CefRefPtr<CefView>, const CefRect&) override { w_->Relayout(); }

 private:
  Window* w_;
  IMPLEMENT_REFCOUNTING(RootDelegate);
};

CefBrowserSettings UiBrowserSettings() {
  CefBrowserSettings s;
  s.background_color = kChromeBg;
  return s;
}

}  // namespace

void Window::Create() {
  vertical_ = Core::Get()->settings().Get<std::string>("ui.tab_layout") == "vertical";
  top_delegate_ = new UiViewDelegate(this, true);
  side_delegate_ = new UiViewDelegate(this, false);
  tab_delegate_ = new TabViewDelegate;
  CefWindow::CreateTopLevelWindow(this);
}

void Window::OnWindowCreated(CefRefPtr<CefWindow> window) {
  window_ = window;
  window->SetBackgroundColor(kChromeBg);
  window->SetTitle("CefBrowser");

  // One HTML shell fills the window; page views are siblings placed above it at the rectangles
  // the layout engine asks for. The root panel has no layout manager on purpose.
  window->SetToFillLayout();
  content_ = CefPanel::CreatePanel(new RootDelegate(this));
  content_->SetBackgroundColor(kChromeBg);
  window->AddChildView(content_);
  top_ = CefBrowserView::CreateBrowserView(Core::Get()->ui_client(), "rb://app/shell.html?role=top", UiBrowserSettings(), nullptr,
                                           Core::Get()->context(false), top_delegate_);
  content_->AddChildView(top_);
  window->Show();
  Relayout();
}

void Window::Relayout() {
  if (!content_ || !top_) return;
  CefRect b = content_->GetBounds();
  top_->SetBounds(CefRect(0, 0, b.width, b.height));
  TabManager& tabs = Core::Get()->tabs();
  Workspace& w = tabs.ws();
  rb::ui::Rect area{inset_l_, inset_t_, (std::max)(0, b.width - inset_l_ - inset_r_), (std::max)(0, b.height - inset_t_ - inset_b_)};
  rb::ui::Mode mode = rb::ui::ModeFromName(w.mode);
  std::vector<int64_t> panes = w.panes;
  if (fullscreen_) {  // page fullscreen: the focused pane alone, over everything
    area = {0, 0, b.width, b.height};
    mode = rb::ui::Mode::Single;
    if (!panes.empty()) panes = {panes[static_cast<size_t>(std::clamp(w.focus, 0, static_cast<int>(panes.size()) - 1))]};
  }
  tiles_ = rb::ui::Tile(mode, static_cast<int>(panes.size()), area, w.ratio, tabs.gap());
  header_ = !fullscreen_ && tabs.headers() && mode != rb::ui::Mode::Single ? kPaneHeader : 0;
  for (auto& t : tabs.tabs()) {
    if (!t->view) continue;
    auto it = std::find(panes.begin(), panes.end(), t->id);
    const size_t slot = static_cast<size_t>(it - panes.begin());
    const bool show = it != panes.end() && slot < tiles_.size() && !pages_hidden_;
    if (show) {
      const rb::ui::Rect& r = tiles_[slot];
      t->view->SetBounds(CefRect(r.x, r.y + header_, r.w, (std::max)(0, r.h - header_)));
    }
    if (t->view->IsVisible() != show) t->view->SetVisible(show);
  }
  if (!Core::Get()->shutting_down()) Core::Get()->Emit("wm", WmJson());
}

// The shell reports where the page area is; kept as insets so a window resize re-tiles at once,
// before the shell had a chance to answer.
void Window::SetViewport(const json& a) {
  if (!content_) return;
  CefRect b = content_->GetBounds();
  // Insets are taken against the size the shell saw, and a page area may never swallow the whole
  // window: a fully covered shell gets no frames and could not correct a wrong report.
  const int ww = a.value("ww", b.width), wh = a.value("wh", b.height);
  if (a.contains("w") && a.contains("h") && ww >= 50 && wh >= 50) {
    const int x = a.value("x", 0), y = a.value("y", 0), w = a.value("w", 0), h = a.value("h", 0);
    const int l = std::clamp(x, 0, ww), t = std::clamp(y, 0, wh), r = std::clamp(ww - x - w, 0, ww), bm = std::clamp(wh - y - h, 0, wh);
    if (l + t + r + bm >= 4) {
      inset_l_ = l;
      inset_t_ = t;
      inset_r_ = r;
      inset_b_ = bm;
    }
  }
  pages_hidden_ = a.value("hidden", false);
  Relayout();
}

json Window::WmJson() {
  TabManager& tabs = Core::Get()->tabs();
  Workspace& w = tabs.ws();
  json tiles = json::array(), list = json::array();
  for (size_t i = 0; i < tiles_.size() && i < w.panes.size(); ++i)
    tiles.push_back({{"slot", i}, {"tab", fullscreen_ ? tabs.active_id() : w.panes[i]}, {"x", tiles_[i].x}, {"y", tiles_[i].y}, {"w", tiles_[i].w}, {"h", tiles_[i].h}});
  for (auto& x : tabs.workspaces()) {
    int n = 0;
    for (auto& t : tabs.tabs()) n += t->ws == x.id && !t->closing ? 1 : 0;
    list.push_back({{"id", x.id}, {"name", x.name}, {"tabs", n}, {"mode", x.mode}});
  }
  return {{"mode", w.mode}, {"ratio", w.ratio}, {"gap", tabs.gap()}, {"headers", tabs.headers()}, {"header", header_}, {"focus", w.focus},
          {"tiles", tiles}, {"workspaces", list}, {"current", w.id}, {"hidden", pages_hidden_}, {"fullscreen", fullscreen_}};
}

void Window::EnsureSidebar() {}

void Window::SetLayoutMode(bool vertical) {
  vertical_ = vertical;
  Relayout();
}

void Window::SetDraggableRegions(const std::vector<CefDraggableRegion>& regions) {
  if (window_) window_->SetDraggableRegions(regions);
}

void Window::SetContentFullscreen(bool fullscreen) {
  if (!window_ || fullscreen == fullscreen_) return;
  fullscreen_ = fullscreen;
  window_->SetFullscreen(fullscreen);
  Relayout();
}

void Window::FocusAddressBar() {
  if (!top_ || !top_->GetBrowser()) return;
  top_->RequestFocus();
  top_->GetBrowser()->GetMainFrame()->ExecuteJavaScript("window.rbFocusAddress&&rbFocusAddress()", "rb://app/shell.html", 0);
}

CefRect Window::GetInitialBounds(CefRefPtr<CefWindow>) {
  auto saved = Core::Get()->db().GetKv("window.bounds");
  if (saved) {
    json j = json::parse(*saved, nullptr, false);
    if (j.is_object() && j.value("w", 0) >= 480 && j.value("h", 0) >= 320) return CefRect(j.value("x", 80), j.value("y", 60), j["w"], j["h"]);
  }
  return CefRect(80, 60, 1360, 860);
}

cef_show_state_t Window::GetInitialShowState(CefRefPtr<CefWindow>) {
  auto saved = Core::Get()->db().GetKv("window.maximized");
  return saved && *saved == "1" ? CEF_SHOW_STATE_MAXIMIZED : CEF_SHOW_STATE_NORMAL;
}

void Window::OnWindowBoundsChanged(CefRefPtr<CefWindow> window, const CefRect& b) {
  if (fullscreen_ || window->IsMinimized()) return;
  bool maxed = window->IsMaximized();
  std::string s = json{{"x", b.x}, {"y", b.y}, {"w", b.width}, {"h", b.height}}.dump();
  Core::Get()->PostStore([maxed, s] {
    Core::Get()->db().SetKv("window.maximized", maxed ? "1" : "0");
    if (!maxed) Core::Get()->db().SetKv("window.bounds", s);
  });
  Core::Get()->Emit("window", {{"maximized", maxed}});
}

bool Window::CanClose(CefRefPtr<CefWindow>) {
  if (force_close_) return true;
  // Close every browser first (session is saved before); the window closes when the last one is gone.
  Core::Get()->BeginShutdown();
  return false;
}

void Window::DestroyShell() {
  CefRefPtr<CefBrowserView> top = top_, side = side_;
  top_ = side_ = nullptr;
  if (top && content_) content_->RemoveChildView(top);
}

void Window::ForceClose() {
  force_close_ = true;
  if (window_) window_->Close();
}

void Window::OnWindowDestroyed(CefRefPtr<CefWindow>) {
  window_ = nullptr;
  top_ = side_ = nullptr;
  body_ = content_ = nullptr;
  body_layout_ = nullptr;
  CefQuitMessageLoop();
}

}  // namespace rbapp
