/*
  This file is part of KDGpu.

  SPDX-FileCopyrightText: 2026 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>

  SPDX-License-Identifier: MIT

  Contact KDAB at <info@kdab.com> for commercial licensing options.
*/

#pragma once

#include <KDGpu/bind_group.h>
#include <KDGpu/bind_group_layout.h>
#include <KDGpu/buffer.h>
#include <KDGpu/command_recorder.h>
#include <KDGpu/compute_pipeline.h>
#include <KDGpu/device.h>
#include <KDGpu/fence.h>
#include <KDGpu/graphics_api.h>
#include <KDGpu/graphics_pipeline.h>
#include <KDGpu/instance.h>
#include <KDGpu/pipeline_layout.h>
#include <KDGpu/queue.h>
#include <KDGpu/texture.h>
#include <KDGpu/texture_view.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct BenchmarkResult {
    std::string name;
    std::string unit;
    double workPerIteration{ 0.0 }; // in "unitDivisor" units, e.g. bytes, FLOPs, pixels
    double unitDivisor{ 1.0 };
    std::vector<double> samplesMs; // sorted ascending

    double minMs() const;
    double medianMs() const;
    double meanMs() const;
    double p95Ms() const;
    double stddevMs() const;
    double throughput(double ms) const; // in "unit"
};

// Headless GPU micro-benchmark harness.
//
// Every benchmark records its workload between two GPU timestamps
// (TopOfPipe / BottomOfPipe) in its own command buffer. The command buffer is
// submitted, waited on with a fence, and the GPU-side duration is read back.
// No window, swapchain or presentation is involved, so results are not
// affected by vsync or compositor scheduling.
class GpuBenchmark
{
public:
    GpuBenchmark();
    ~GpuBenchmark();

    int run();

private:
    struct Benchmark {
        std::string name;
        std::string unit;
        double unitDivisor{ 1.0 };
        double workPerIteration{ 0.0 };
        std::function<void(KDGpu::CommandRecorder &)> record;
    };

    bool initializeDevice();
    void initializeBufferResources();
    bool initializeComputePipelines();
    bool initializeFillRateResources();
    std::vector<Benchmark> createBenchmarks();

    std::optional<double> timeOnce(const Benchmark &benchmark);
    std::optional<BenchmarkResult> runBenchmark(const Benchmark &benchmark);

    void printAdapterInfo() const;
    void printResults(const std::vector<BenchmarkResult> &results) const;

    // Order matters: members are destroyed in reverse order and the device
    // must outlive every resource created from it.
    std::unique_ptr<KDGpu::GraphicsApi> m_api;
    KDGpu::Instance m_instance;
    KDGpu::Adapter *m_adapter{ nullptr };
    KDGpu::Device m_device;
    KDGpu::Queue m_queue;
    KDGpu::Fence m_fence;

    // Bandwidth resources
    uint64_t m_bufferSize{ 0 };
    KDGpu::Buffer m_srcBuffer;
    KDGpu::Buffer m_dstBuffer;

    // Compute bandwidth
    KDGpu::BindGroupLayout m_bandwidthBindGroupLayout;
    KDGpu::BindGroup m_bandwidthBindGroup;
    KDGpu::PushConstantRange m_bandwidthPushConstantRange;
    KDGpu::PipelineLayout m_bandwidthPipelineLayout;
    KDGpu::ComputePipeline m_bandwidthPipeline;

    // Compute ALU
    KDGpu::Buffer m_aluOutputBuffer;
    KDGpu::BindGroupLayout m_aluBindGroupLayout;
    KDGpu::BindGroup m_aluBindGroup;
    KDGpu::PushConstantRange m_aluPushConstantRange;
    KDGpu::PipelineLayout m_aluPipelineLayout;
    KDGpu::ComputePipeline m_aluPipeline;

    // Fill rate
    KDGpu::Texture m_fillRateTarget;
    KDGpu::TextureView m_fillRateTargetView;
    KDGpu::PipelineLayout m_fillRatePipelineLayout;
    KDGpu::GraphicsPipeline m_fillRatePipeline;
};
