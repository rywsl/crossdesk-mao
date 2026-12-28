// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <stddef.h>

#ifdef _WIN32
#if defined(MAO_DESKTOP_CONTROL_BUILD)
#define MAO_DESKTOP_CONTROL_API __declspec(dllexport)
#else
#define MAO_DESKTOP_CONTROL_API __declspec(dllimport)
#endif
#else
#define MAO_DESKTOP_CONTROL_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void* mao_desktop_control_handle;

// Create a library-owned desktop capability from a trusted bind object. The
// bind JSON is retained but screen capture and input backends are initialized
// only when the first display operation is requested.
MAO_DESKTOP_CONTROL_API mao_desktop_control_handle mao_desktop_control_create(const char* bind_json);

// Dispatch one bounded JSON request. The returned UTF-8 JSON buffer belongs to
// the caller and must be released with mao_desktop_control_free_response.
MAO_DESKTOP_CONTROL_API const char* mao_desktop_control_request(mao_desktop_control_handle handle,
                                                     const char* request_json);

MAO_DESKTOP_CONTROL_API void mao_desktop_control_free_response(const char* response);
MAO_DESKTOP_CONTROL_API void mao_desktop_control_destroy(mao_desktop_control_handle handle);

#ifdef __cplusplus
}
#endif
