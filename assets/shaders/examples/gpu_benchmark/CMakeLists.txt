# This file is part of KDGpu.
#
# SPDX-FileCopyrightText: 2026 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>
#
# SPDX-License-Identifier: MIT
#
# Contact KDAB at <info@kdab.com> for commercial licensing options.
#

kdgpu_compileshader(KDGpu_GpuBenchmark_Bandwidth bandwidth.comp bandwidth.comp.spv)
kdgpu_compileshader(KDGpu_GpuBenchmark_Alu alu.comp alu.comp.spv)
kdgpu_compileshader(KDGpu_GpuBenchmark_FillRateVert fillrate.vert fillrate.vert.spv)
kdgpu_compileshader(KDGpu_GpuBenchmark_FillRateFrag fillrate.frag fillrate.frag.spv)

add_custom_target(
    KDGpu_GpuBenchmarkShaders ALL
    DEPENDS KDGpu_GpuBenchmark_Bandwidth KDGpu_GpuBenchmark_Alu KDGpu_GpuBenchmark_FillRateVert
            KDGpu_GpuBenchmark_FillRateFrag
    COMMENT "Target to compile the GPU benchmark shaders"
)
