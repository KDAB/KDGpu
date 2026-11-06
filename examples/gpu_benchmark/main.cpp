/*
  This file is part of KDGpu.

  SPDX-FileCopyrightText: 2026 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>

  SPDX-License-Identifier: MIT

  Contact KDAB at <info@kdab.com> for commercial licensing options.
*/

#include "gpu_benchmark.h"

#include <KDFoundation/core_application.h>

int main()
{
    // No window and no event loop: the application object is only needed so
    // that KDGpuExample::assetDir() can locate the compiled shaders.
    KDFoundation::CoreApplication app;

    GpuBenchmark benchmark;
    return benchmark.run();
}
