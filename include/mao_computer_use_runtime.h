// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#if defined(MAO_COMPUTER_USE_RUNTIME_BUILD)
#define MAO_COMPUTER_USE_RUNTIME_API __declspec(dllexport)
#else
#define MAO_COMPUTER_USE_RUNTIME_API __declspec(dllimport)
#endif
#else
#define MAO_COMPUTER_USE_RUNTIME_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef void* mao_computer_use_runtime_handle;

// Create a library-owned desktop capability from a trusted bind object. The
// default display backend is lazy. An explicit Windows targetScope="window"
// reserves the authorized HWND/PID/creation identity at creation, accepts
// read-only JSON capture and cannot open display or input backends.
MAO_COMPUTER_USE_RUNTIME_API mao_computer_use_runtime_handle mao_computer_use_runtime_create(const char* bind_json);

// Dispatch one bounded JSON request. The returned UTF-8 JSON buffer belongs to
// the caller and must be released with mao_computer_use_runtime_free_response.
MAO_COMPUTER_USE_RUNTIME_API const char* mao_computer_use_runtime_request(mao_computer_use_runtime_handle handle,
                                                     const char* request_json);

// Optional when bind advertises captureBgrx32. Pass the normal capture request
// with positive width and height bounds (each <= 16384, area <= 16777216)
// and a caller-owned buffer of at least width * height * 4 bytes. On success
// the returned JSON contains the fitted width and height, frame and epoch.
// Read exactly that many packed top-down BGRX pixels. Ignore pixels on error.
// Release the JSON with mao_computer_use_runtime_free_response as usual.
MAO_COMPUTER_USE_RUNTIME_API const char* mao_computer_use_runtime_capture_bgrx32(
    mao_computer_use_runtime_handle handle, const char* request_json,
    uint8_t* pixels, uint32_t capacity);

MAO_COMPUTER_USE_RUNTIME_API void mao_computer_use_runtime_free_response(const char* response);
MAO_COMPUTER_USE_RUNTIME_API void mao_computer_use_runtime_destroy(mao_computer_use_runtime_handle handle);

// MCU and model resources are linked into the same MAO runtime library. These
// metadata functions copy into caller-owned buffers and never expose internal
// pointers. The resource bytes are present only in a release build that was
// configured with the pinned V1.4 INT8 resource directory.
MAO_COMPUTER_USE_RUNTIME_API uint32_t mcu_combo_abi_version(void);
MAO_COMPUTER_USE_RUNTIME_API uint32_t mcu_combo_v621_resource_count(void);
MAO_COMPUTER_USE_RUNTIME_API size_t mcu_combo_v621_manifest(uint8_t* out, size_t capacity);
MAO_COMPUTER_USE_RUNTIME_API size_t mcu_combo_v621_resource_info(uint32_t index,
                                                                  uint8_t* out,
                                                                  size_t capacity);
MAO_COMPUTER_USE_RUNTIME_API size_t mcu_combo_v621_resource_bytes(uint32_t index,
                                                                   size_t offset,
                                                                   uint8_t* out,
                                                                   size_t capacity);
MAO_COMPUTER_USE_RUNTIME_API size_t mcu_combo_provider_manifest(uint8_t* out, size_t capacity);

#ifdef __cplusplus
}
#endif
