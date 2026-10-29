/*
  This file is part of KDGpu.

  SPDX-FileCopyrightText: 2026 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>

  SPDX-License-Identifier: MIT

  Contact KDAB at <info@kdab.com> for commercial licensing options.
*/

#pragma once

#include <KDGpu/utils/logging.h>

// WARNING! Only include this from cpp files so it does not leak to the public API!

// Handle validation is enabled for Debug and strict builds. When a handle passed to a
// command does not resolve to a live resource (invalid, destroyed or stale handle), we
// log an error and skip the command instead of dereferencing a null pointer.
// The optional extra argument is the value to return from non-void functions.
#if !defined(NDEBUG) || defined(KDGPU_STRICT_MODE)
#define KDGPU_HANDLE_VALIDATION 1
#endif

#if defined(KDGPU_HANDLE_VALIDATION)
#define KDGPU_VALIDATE_RESOURCE(resource, ...)                                                                       \
    do {                                                                                                             \
        if ((resource) == nullptr) {                                                                                 \
            SPDLOG_LOGGER_ERROR(KDGpu::Logger::logger(), "{}: invalid or destroyed handle for {}, skipping command", \
                                __func__, #resource);                                                                \
            return __VA_ARGS__;                                                                                      \
        }                                                                                                            \
    } while (false)
#else
#define KDGPU_VALIDATE_RESOURCE(resource, ...) \
    do {                                       \
    } while (false)
#endif
