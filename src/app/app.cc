#include "app.h"

#include <windows.h>

#include "base.h"
#include "common/util.h"
#include "core.h"

namespace rbapp {

namespace {

// Installed in every web frame before page script runs. It only counts live RTCPeerConnection
// objects and remembers contenteditable edits, so the Memory Manager can protect such tabs.
const char kActivityHook[] = R"JS((function(){var k=Symbol.for('rb.act');if(window[k])return;var s={n:0,ce:0};
Object.defineProperty(window,k,{value:s});var O=window.RTCPeerConnection;
if(O){var W=function(a,b){var pc=new O(a,b),done=false;s.n++;
function chk(){if(!done&&(pc.connectionState==='closed'||pc.signalingState==='closed')){done=true;s.n--;}}
pc.addEventListener('connectionstatechange',chk);pc.addEventListener('signalingstatechange',chk);
var c=pc.close;pc.close=function(){var r=c.apply(pc,arguments);chk();return r;};return pc;};
W.prototype=O.prototype;Object.setPrototypeOf(W,O);window.RTCPeerConnection=W;
if(window.webkitRTCPeerConnection)window.webkitRTCPeerConnection=W;}
addEventListener('input',function(e){var t=e.target;if(t&&t.isContentEditable)s.ce=1;},true);})();)JS";

const char kActivityProbe[] = R"JS((function(){var m=document.querySelectorAll('video,audio'),p=0,a=0,d=0;
for(var i=0;i<m.length;i++){var e=m[i];if(!e.paused&&!e.ended&&e.readyState>2){p=1;if(!e.muted&&e.volume>0)a=1;}}
var f=document.querySelectorAll('textarea,input:not([type]),input[type=text],input[type=email],input[type=url],input[type=tel],input[type=number]');
for(var j=0;j<f.length&&!d;j++){var x=f[j];if(x.value&&x.value!==x.defaultValue&&!x.readOnly&&!x.disabled)d=1;}
var s=window[Symbol.for('rb.act')]||{n:0,ce:0};if(s.ce)d=1;
return p|(a<<1)|(d<<2)|((s.n>0?1:0)<<3);})())JS";

bool IsInternalFrame(CefRefPtr<CefFrame> frame) {
  return rb::StartsWith(frame->GetURL().ToString(), "rb://app/");
}

}  // namespace

void App::OnBeforeCommandLineProcessing(const CefString& process_type, CefRefPtr<CefCommandLine> cl) {
  if (!process_type.empty()) return;
  // No background traffic the user did not ask for: no telemetry, component updates, pings.
  cl->AppendSwitch("disable-background-networking");
  cl->AppendSwitch("disable-component-update");
  cl->AppendSwitch("disable-domain-reliability");
  cl->AppendSwitch("no-pings");
  cl->AppendSwitch("no-first-run");
  cl->AppendSwitch("no-default-browser-check");
  Core::ApplyEarlySwitches(cl);
}

void App::OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) {
  registrar->AddCustomScheme("rb", CEF_SCHEME_OPTION_STANDARD | CEF_SCHEME_OPTION_SECURE | CEF_SCHEME_OPTION_CORS_ENABLED |
                                       CEF_SCHEME_OPTION_FETCH_ENABLED);
}

void App::OnContextInitialized() { Core::Get()->Start(); }

void App::Shutdown() { Core::Get()->Stop(); }

bool App::OnAlreadyRunningAppRelaunch(CefRefPtr<CefCommandLine> cl, const CefString&) {
  std::vector<CefString> args;
  cl->GetArguments(args);
  std::vector<std::string> urls;
  for (auto& a : args) urls.push_back(a.ToString());
  Core::Get()->OnRelaunch(urls);
  return true;
}

// ---- renderer process ----

void App::OnWebKitInitialized() {
  CefMessageRouterConfig config;
  renderer_router_ = CefMessageRouterRendererSide::Create(config);
}

void App::OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefV8Context> context) {
  if (IsInternalFrame(frame)) {
    // window.cefQuery exists only on the browser's own pages, never on web content.
    renderer_router_->OnContextCreated(browser, frame, context);
    return;
  }
  CefRefPtr<CefV8Value> rv;
  CefRefPtr<CefV8Exception> ex;
  context->Eval(kActivityHook, "rb://hook", 1, rv, ex);
}

void App::OnContextReleased(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefRefPtr<CefV8Context> context) {
  renderer_router_->OnContextReleased(browser, frame, context);
}

bool App::OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame, CefProcessId source,
                                   CefRefPtr<CefProcessMessage> message) {
  if (renderer_router_->OnProcessMessageReceived(browser, frame, source, message)) return true;
  if (message->GetName() == kMsgProbe) {
    int flags = 0, scroll = 0;
    CefRefPtr<CefV8Context> ctx = frame->GetV8Context();
    if (ctx && ctx->Enter()) {
      CefRefPtr<CefV8Value> rv;
      CefRefPtr<CefV8Exception> ex;
      if (ctx->Eval(kActivityProbe, "rb://probe", 1, rv, ex) && rv && rv->IsInt()) flags = rv->GetIntValue();
      if (ctx->Eval("Math.round(window.scrollY)|0", "rb://probe", 1, rv, ex) && rv && rv->IsInt()) scroll = rv->GetIntValue();
      ctx->Exit();
    }
    CefRefPtr<CefProcessMessage> reply = CefProcessMessage::Create(kMsgFacts);
    auto args = reply->GetArgumentList();
    args->SetInt(0, message->GetArgumentList()->GetInt(0));
    args->SetInt(1, static_cast<int>(GetCurrentProcessId()));
    args->SetInt(2, flags);
    args->SetInt(3, scroll);
    frame->SendProcessMessage(PID_BROWSER, reply);
    return true;
  }
  return false;
}

}  // namespace rbapp
