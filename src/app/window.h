// The single top-level window: frameless CEF Views window with an HTML shell (top bar,
// optional vertical tab sidebar) and a content area that hosts one BrowserView per loaded tab.
#pragma once
#include "core.h"
#include "ui/tiling.h"
#include "include/views/cef_box_layout.h"
#include "include/views/cef_browser_view_delegate.h"
#include "include/views/cef_panel.h"
#include "include/views/cef_window_delegate.h"

namespace rbapp {

class Window : public CefWindowDelegate {
 public:
  Window() = default;
  void Create();

  CefRefPtr<CefWindow> window() { return window_; }
  CefRefPtr<CefPanel> content() { return content_; }
  CefRefPtr<CefBrowserViewDelegate> tab_delegate() { return tab_delegate_; }
  bool vertical() const { return vertical_; }

  void SetLayoutMode(bool vertical);
  void Relayout();  // places the shell and the visible page views, emits "wm"
  void SetViewport(const json& args);  // {x, y, w, h, hidden} from the shell
  json WmJson();
  void SetDraggableRegions(const std::vector<CefDraggableRegion>& regions);
  void SetContentFullscreen(bool fullscreen);
  void FocusAddressBar();
  void ForceClose();
  void DestroyShell();  // removes the shell views, which destroys their browsers

  // CefWindowDelegate
  void OnWindowCreated(CefRefPtr<CefWindow> window) override;
  void OnWindowDestroyed(CefRefPtr<CefWindow> window) override;
  void OnWindowBoundsChanged(CefRefPtr<CefWindow> window, const CefRect& new_bounds) override;
  bool CanClose(CefRefPtr<CefWindow> window) override;
  CefRect GetInitialBounds(CefRefPtr<CefWindow> window) override;
  cef_show_state_t GetInitialShowState(CefRefPtr<CefWindow> window) override;
  bool IsFrameless(CefRefPtr<CefWindow> window) override { return true; }
  bool CanResize(CefRefPtr<CefWindow> window) override { return true; }
  bool CanMaximize(CefRefPtr<CefWindow> window) override { return true; }
  bool CanMinimize(CefRefPtr<CefWindow> window) override { return true; }
  cef_runtime_style_t GetWindowRuntimeStyle() override { return CEF_RUNTIME_STYLE_ALLOY; }

 private:
  void EnsureSidebar();
  CefRefPtr<CefWindow> window_;
  CefRefPtr<CefBrowserView> top_, side_;
  CefRefPtr<CefPanel> body_, content_;
  CefRefPtr<CefBoxLayout> body_layout_;
  CefRefPtr<CefBrowserViewDelegate> top_delegate_, side_delegate_, tab_delegate_;
  int inset_l_ = 0, inset_t_ = 84, inset_r_ = 0, inset_b_ = 0;  // page area; 84 until the shell reports
  bool pages_hidden_ = false;
  int header_ = 0;
  std::vector<rb::ui::Rect> tiles_;
  bool vertical_ = false;
  bool fullscreen_ = false;
  bool force_close_ = false;
  IMPLEMENT_REFCOUNTING(Window);
  DISALLOW_COPY_AND_ASSIGN(Window);
};

}  // namespace rbapp
