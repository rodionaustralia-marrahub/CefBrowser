# CefBrowser application: a DLL loaded by CEF's signed bootstrap.exe (required for the
# Chromium sandbox on Windows since CEF 138). bootstrap.exe is copied as CefBrowser.exe.
set(CEF_TARGET "CefBrowser")
set(CEF_TARGET_OUT_DIR "${CMAKE_BINARY_DIR}/out")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CEF_TARGET_OUT_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CEF_TARGET_OUT_DIR}")

file(GLOB RB_APP_SRCS CONFIGURE_DEPENDS *.cc *.h)

ADD_LOGICAL_TARGET("libcef_lib" "${CEF_LIB_DEBUG}" "${CEF_LIB_RELEASE}")

if(NOT USE_SANDBOX)
  message(FATAL_ERROR "CefBrowser must be built with the CEF sandbox enabled")
endif()

add_library(${CEF_TARGET} SHARED ${RB_APP_SRCS})
SET_LIBRARY_TARGET_PROPERTIES(${CEF_TARGET})
# CEF's helper macros force C++17 flags; the project standard is C++20.
target_compile_options(${CEF_TARGET} PRIVATE /std:c++20 /wd4100 /wd4127 /wd4244 /wd4267 /wd4456 /wd4457 /wd4458 /wd4702)
target_include_directories(${CEF_TARGET} PRIVATE ${CEF_ROOT} ${CMAKE_SOURCE_DIR}/src/app)
add_dependencies(${CEF_TARGET} libcef_dll_wrapper)
# Release builds verify updates with the production key; dev builds keep the test key (src/app/updater.h).
if(RB_UPDATE_KEY_FILE)
  file(STRINGS "${RB_UPDATE_KEY_FILE}" RB_UPDATE_PUBLIC_KEY LIMIT_COUNT 1)
  target_compile_definitions(${CEF_TARGET} PRIVATE RB_UPDATE_PUBLIC_KEY="${RB_UPDATE_PUBLIC_KEY}")
endif()
target_link_libraries(${CEF_TARGET} libcef_lib libcef_dll_wrapper rb_core ntdll ${CEF_STANDARD_LIBS})

COPY_SINGLE_FILE(${CEF_TARGET} ${CEF_BINARY_DIR}/bootstrap.exe ${CEF_TARGET_OUT_DIR}/${CEF_TARGET}.exe)
COPY_FILES("${CEF_TARGET}" "${CEF_BINARY_FILES}" "${CEF_BINARY_DIR}" "${CEF_TARGET_OUT_DIR}")
COPY_FILES("${CEF_TARGET}" "${CEF_RESOURCE_FILES}" "${CEF_RESOURCE_DIR}" "${CEF_TARGET_OUT_DIR}")
add_custom_command(TARGET ${CEF_TARGET} POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/src/ui" "${CEF_TARGET_OUT_DIR}/ui"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/resources" "${CEF_TARGET_OUT_DIR}/resources"
  VERBATIM)
target_link_options(${CEF_TARGET} PRIVATE /MAP)  # symbol map for crash triage (tools/dump-stack.py)
SET_LPAC_ACLS("${CEF_TARGET}")

# Privileged helper and the pinned third-party tools live next to the browser.
add_dependencies(${CEF_TARGET} rb_netsvc)
set(RB_TP "${CMAKE_SOURCE_DIR}/third_party/bin")
add_custom_command(TARGET ${CEF_TARGET} POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:rb_netsvc>" "${CEF_TARGET_OUT_DIR}/rb_netsvc.exe"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CEF_TARGET_OUT_DIR}/bin/xray"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RB_TP}/xray/xray.exe" "${RB_TP}/xray/LICENSE" "${RB_TP}/xray/geoip.dat" "${RB_TP}/xray/geosite.dat" "${CEF_TARGET_OUT_DIR}/bin/xray"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${RB_TP}/flowseal/bin" "${CEF_TARGET_OUT_DIR}/bin/flowseal/bin"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${RB_TP}/flowseal/lists" "${CEF_TARGET_OUT_DIR}/bin/flowseal/lists"
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${RB_TP}/flowseal/lua" "${CEF_TARGET_OUT_DIR}/bin/flowseal/lua"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RB_TP}/flowseal/LICENSE.txt" "${CEF_TARGET_OUT_DIR}/bin/flowseal/LICENSE.txt"
  # the three user lists Flowseal's service.bat creates on first run
  COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/tools/stage-flowseal.ps1" "${RB_TP}/flowseal" "${CEF_TARGET_OUT_DIR}/bin/flowseal"
  VERBATIM)

# UI files are plain text: copy them on every build, not only when the DLL relinks.
add_custom_target(rb_ui_files ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/src/ui" "${CEF_TARGET_OUT_DIR}/ui"
  VERBATIM)
add_dependencies(rb_ui_files ${CEF_TARGET})
