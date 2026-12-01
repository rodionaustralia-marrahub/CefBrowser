#pragma once
#include "include/cef_client.h"

namespace rbapp {

CefRefPtr<CefClient> CreateTabClient();
CefRefPtr<CefClient> CreateUiClient();

// Answers a pending permission prompt shown in the shell (ipc "perm.answer").
void AnswerPermission(int id, bool allow);
// Dispatches a named browser command ("new-tab", "reload", "devtools", ...) for the active tab.
bool RunCommand(const std::string& name);
void CopyTextToClipboard(const std::string& utf8);

}  // namespace rbapp
