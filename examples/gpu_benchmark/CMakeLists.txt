# This file is part of KDGpu.
#
# SPDX-FileCopyrightText: 2026 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>
#
# SPDX-License-Identifier: MIT
#
# Contact KDAB at <info@kdab.com> for commercial licensing options.
#

project(
    kdgpu_gpu_benchmark
    VERSION 0.1
    LANGUAGES CXX
)

# Headless command line tool: no window is created, KDGpuExample is only used to
# locate the shader assets. CONSOLE keeps stdout visible on Windows.
add_kdgpu_example(
    NAME
    ${PROJECT_NAME}
    CONSOLE
    SOURCES
    main.cpp
    gpu_benchmark.cpp
    gpu_benchmark.h
    LIBS
    KDGpu::KDGpuExample
)

# The benchmark results are reported through SPDLOG_INFO: make sure those calls are
# never compiled out, whatever the build type or global spdlog configuration.
target_compile_definitions(${PROJECT_NAME} PRIVATE SPDLOG_ACTIVE_LEVEL=SPDLOG_LEVEL_INFO)

# Make sure the shaders are compiled when only this target is built
add_dependencies(${PROJECT_NAME} KDGpu_GpuBenchmarkShaders)
