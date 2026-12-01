// CefApp for every process type.
#pragma once
#include "include/cef_app.h"
#include "include/wrapper/cef_message_router.h"

namespace rbapp {

inline const char kMsgProbe[] = "rb.probe";  // browser -> renderer frame: report page activity
inline const char kMsgFacts[] = "rb.facts";  // renderer frame -> browser: [seq, pid, flags]
enum FactFlags { kFactPlaying = 1, kFactAudible = 2, kFactDirtyForm = 4, kFactWebRtc = 8 };

class App : public CefApp, public CefBrowserProcessHandler, public CefRenderProcessHandler {
 public:
  App() = default;
  void Shutdown();

  // CefApp
  CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
  CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override { return this; }
  void OnBeforeCommandLineProcessing(const CefString& process_type, CefRefPtr<CefCommandLine> command_line) override;
  void OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) override;

  // CefBrowserProcessHandler
  void OnContextInitialized() override;
  bool OnAlreadyRunningAppRelaunch(CefRefPtr<CefCommandLine> command_line, const CefString& current_directory) override;

  // CefRenderProcessHandler
  void OnWebKitInitialized() override;
  void OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefV8Context> context) override;
  void OnContextReleased(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefV8Context> context) override;
  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefProcessId source_process,
                                CefRefPtr<CefProcessMessage> message) override;

 private:
  CefRefPtr<CefMessageRouterRendererSide> renderer_router_;
  IMPLEMENT_REFCOUNTING(App);
  DISALLOW_COPY_AND_ASSIGN(App);
};

}  // namespace rbapp
