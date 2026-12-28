// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <stddef.h>

#ifdef _WIN32
#if defined(MAO_CROSSDESK_BUILD)
#define MAO_CROSSDESK_API __declspec(dllexport)
#else
#define MAO_CROSSDESK_API __declspec(dllimport)
#endif
#else
#define MAO_CROSSDESK_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void* mao_crossdesk_handle;

// Create a library-owned desktop capability from a trusted bind object. The
// bind JSON is retained but screen capture and input backends are initialized
// only when the first display operation is requested.
MAO_CROSSDESK_API mao_crossdesk_handle mao_crossdesk_create(const char* bind_json);

// Dispatch one bounded JSON request. The returned UTF-8 JSON buffer belongs to
// the caller and must be released with mao_crossdesk_free_response.
MAO_CROSSDESK_API const char* mao_crossdesk_request(mao_crossdesk_handle handle,
                                                     const char* request_json);

MAO_CROSSDESK_API void mao_crossdesk_free_response(const char* response);
MAO_CROSSDESK_API void mao_crossdesk_destroy(mao_crossdesk_handle handle);

#ifdef __cplusplus
}
#endif
