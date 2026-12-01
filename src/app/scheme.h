#pragma once
#include "include/cef_request_context.h"

namespace rbapp {
void RegisterSchemes(CefRefPtr<CefRequestContext> context);
}
