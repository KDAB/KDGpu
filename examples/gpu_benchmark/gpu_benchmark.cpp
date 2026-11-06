/*
  This file is part of KDGpu.

  SPDX-FileCopyrightText: 2026 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>

  SPDX-License-Identifier: MIT

  Contact KDAB at <info@kdab.com> for commercial licensing options.
*/

#include "gpu_benchmark.h"

#include <KDGpu/bind_group_layout_options.h>
#include <KDGpu/bind_group_options.h>
#include <KDGpu/buffer_options.h>
#include <KDGpu/compute_pass_command_recorder.h>
#include <KDGpu/compute_pipeline_options.h>
#include <KDGpu/graphics_pipeline_options.h>
#include <KDGpu/memory_barrier.h>
#include <KDGpu/pipeline_layout_options.h>
#include <KDGpu/render_pass_command_recorder.h>
#include <KDGpu/render_pass_command_recorder_options.h>
#include <KDGpu/texture_options.h>
#include <KDGpu/timestamp_query_recorder.h>
#include <KDGpu/timestamp_query_recorder_options.h>
#include <KDGpu/utils/spirv.h>
#include <KDGpu/vulkan/vulkan_graphics_api.h>

#include <KDGpuExample/kdgpuexample.h>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>

using namespace KDGpu;

namespace {

// Measurement settings
constexpr uint32_t WARMUP_ITERATIONS = 5; // untimed, lets clocks ramp up
constexpr uint32_t ITERATIONS = 20;
constexpr uint64_t BUFFER_SIZE = 256ull * 1024ull * 1024ull; // bandwidth tests, clamped to maxStorageBufferRange

// Compute ALU workload
constexpr uint32_t ALU_WORKGROUP_SIZE = 256;
constexpr uint32_t ALU_WORKGROUP_COUNT = 4096; // 1M invocations
constexpr uint32_t ALU_ITERATIONS = 2048;
constexpr double ALU_FLOPS_PER_ITERATION = 8.0 * 4.0 * 2.0; // 8 vec4 FMA chains, FMA = 2 FLOPs

// Compute bandwidth workload
constexpr uint32_t BANDWIDTH_WORKGROUP_SIZE = 256;
constexpr uint32_t BANDWIDTH_MAX_WORKGROUP_COUNT = 16384; // grid-stride loop covers the rest

// Fill rate workload
constexpr uint32_t FILL_RATE_SIZE = 4096;
constexpr uint32_t FILL_RATE_LAYERS = 16; // full-screen triangles drawn on top of each other
constexpr Format FILL_RATE_FORMAT = Format::R8G8B8A8_UNORM;

struct BandwidthPushConstants {
    uint32_t elementCount;
    float scale;
};

struct AluPushConstants {
    uint32_t iterations;
    float mulValue;
    float addValue;
};

ShaderModule loadShader(Device &device, const std::string &name)
{
    const std::string path = KDGpuExample::assetDir().file("shaders/examples/gpu_benchmark/" + name).path();
    const std::optional<std::vector<uint32_t>> code = KDGpu::readSpirvFile(path);
    if (!code) {
        SPDLOG_ERROR("Failed to load shader {}", path);
        return {};
    }
    return device.createShaderModule(*code);
}

std::string versionToString(uint32_t version)
{
    return std::format("{}.{}.{}", (version >> 22) & 0x7f, (version >> 12) & 0x3ff, version & 0xfff);
}

} // namespace

double BenchmarkResult::minMs() const
{
    return samplesMs.front();
}

double BenchmarkResult::medianMs() const
{
    // samples are sorted in asceneding order
    const size_t n = samplesMs.size();
    return (n % 2) ? samplesMs[n / 2] : 0.5 * (samplesMs[n / 2 - 1] + samplesMs[n / 2]);
}

double BenchmarkResult::meanMs() const
{
    return std::accumulate(samplesMs.begin(), samplesMs.end(), 0.0) / double(samplesMs.size());
}

double BenchmarkResult::p95Ms() const
{
    // Nearest-rank percentile, samples are sorted in asceneding order
    const size_t rank = static_cast<size_t>(std::ceil(0.95 * double(samplesMs.size())));
    return samplesMs[std::clamp<size_t>(rank, 1, samplesMs.size()) - 1];
}

double BenchmarkResult::stddevMs() const
{
    const double mean = meanMs();
    double sq = 0.0;
    for (const double s : samplesMs)
        sq += (s - mean) * (s - mean);
    return std::sqrt(sq / double(samplesMs.size()));
}

// in units per seconds
double BenchmarkResult::throughput(double ms) const
{
    return (workPerIteration / unitDivisor) / (ms * 1.0e-3);
}

GpuBenchmark::GpuBenchmark()
    : m_api(std::make_unique<VulkanGraphicsApi>())
{
}

GpuBenchmark::~GpuBenchmark()
{
    if (m_device.isValid())
        m_device.waitUntilIdle();
}

int GpuBenchmark::run()
{
    // Results are reported at info level: make sure the default logger lets them through.
    if (spdlog::get_level() > spdlog::level::info)
        spdlog::set_level(spdlog::level::info);

    // No validation layers: they would distort the measurements.
    m_instance = m_api->createInstance(InstanceOptions{
            .applicationName = "gpu_benchmark",
            .applicationVersion = KDGPU_MAKE_API_VERSION(0, 1, 0, 0),
    });

    if (!initializeDevice())
        return 1;

    initializeBufferResources();
    if (!initializeComputePipelines() || !initializeFillRateResources())
        return 1;

    const std::vector<Benchmark> benchmarks = createBenchmarks();

    printAdapterInfo();

#if !defined(NDEBUG)
    SPDLOG_WARN("This is a debug build. Debug builds of KDGpu enable the Vulkan validation "
                "layers, which can distort timings. Use a release build for real numbers.");
#endif

    std::vector<BenchmarkResult> results;
    for (const Benchmark &b : benchmarks) {
        SPDLOG_INFO("Running {}...", b.name);
        auto result = runBenchmark(b);
        if (!result) {
            SPDLOG_ERROR("Benchmark {} failed", b.name);
            return 1;
        }
        results.push_back(std::move(*result));
    }

    printResults(results);

    return 0;
}

bool GpuBenchmark::initializeDevice()
{
    m_adapter = m_instance.selectAdapter(AdapterDeviceType::Default);
    if (!m_adapter) {
        SPDLOG_ERROR("No Vulkan adapter found");
        return false;
    }

    m_device = m_adapter->createDevice(DeviceOptions{ .requestedFeatures = m_adapter->features() });
    m_queue = m_device.queues()[0];
    m_fence = m_device.createFence(FenceOptions{ .createSignalled = false });

    if (m_queue.timestampValidBits() == 0) {
        SPDLOG_ERROR("The selected queue does not support timestamp queries, cannot benchmark");
        return false;
    }

    return true;
}

void GpuBenchmark::initializeBufferResources()
{
    const AdapterLimits &limits = m_adapter->properties().limits;

    // The whole buffer is bound as a storage buffer, so it must fit in maxStorageBufferRange.
    m_bufferSize = std::min<uint64_t>(BUFFER_SIZE, limits.maxStorageBufferRange);
    m_bufferSize -= m_bufferSize % 256; // keep it vec4 and alignment friendly
    if (m_bufferSize != BUFFER_SIZE) {
        SPDLOG_WARN("Buffer size clamped to {:.1f} MiB (maxStorageBufferRange)",
                    double(m_bufferSize) / (1024.0 * 1024.0));
    }

    const BufferUsageFlags usage = BufferUsageFlagBits::StorageBufferBit |
            BufferUsageFlagBits::TransferSrcBit |
            BufferUsageFlagBits::TransferDstBit;

    m_srcBuffer = m_device.createBuffer(BufferOptions{
            .label = "BenchmarkSrc",
            .size = m_bufferSize,
            .usage = usage,
            .memoryUsage = MemoryUsage::GpuOnly,
    });
    m_dstBuffer = m_device.createBuffer(BufferOptions{
            .label = "BenchmarkDst",
            .size = m_bufferSize,
            .usage = usage,
            .memoryUsage = MemoryUsage::GpuOnly,
    });
    m_aluOutputBuffer = m_device.createBuffer(BufferOptions{
            .label = "AluOutput",
            .size = uint64_t(ALU_WORKGROUP_COUNT) * ALU_WORKGROUP_SIZE * 4 * sizeof(float),
            .usage = BufferUsageFlagBits::StorageBufferBit,
            .memoryUsage = MemoryUsage::GpuOnly,
    });

    // Touch the memory once so that no benchmark pays for first-use page faults
    // or lazy allocation.
    CommandRecorder recorder = m_device.createCommandRecorder();
    recorder.clearBuffer(BufferClear{ .dstBuffer = m_srcBuffer, .byteSize = m_bufferSize, .clearValue = 0x3f800000 }); // 1.0f
    recorder.clearBuffer(BufferClear{ .dstBuffer = m_dstBuffer, .byteSize = m_bufferSize, .clearValue = 0 });
    CommandBuffer commandBuffer = recorder.finish();
    m_queue.submit(SubmitOptions{ .commandBuffers = { commandBuffer } });
    m_queue.waitUntilIdle();
}

bool GpuBenchmark::initializeComputePipelines()
{
    // Bandwidth: src (read) -> dst (write)
    {
        m_bandwidthBindGroupLayout = m_device.createBindGroupLayout(BindGroupLayoutOptions{
                .bindings = {
                        { .binding = 0, .resourceType = ResourceBindingType::StorageBuffer, .shaderStages = ShaderStageFlagBits::ComputeBit },
                        { .binding = 1, .resourceType = ResourceBindingType::StorageBuffer, .shaderStages = ShaderStageFlagBits::ComputeBit },
                },
        });
        m_bandwidthPushConstantRange = PushConstantRange{
            .offset = 0,
            .size = sizeof(BandwidthPushConstants),
            .shaderStages = ShaderStageFlagBits::ComputeBit,
        };
        m_bandwidthPipelineLayout = m_device.createPipelineLayout(PipelineLayoutOptions{
                .bindGroupLayouts = { m_bandwidthBindGroupLayout },
                .pushConstantRanges = { m_bandwidthPushConstantRange },
        });
        const ShaderModule shader = loadShader(m_device, "bandwidth.comp.spv");
        if (!shader.isValid())
            return false;
        m_bandwidthPipeline = m_device.createComputePipeline(ComputePipelineOptions{
                .layout = m_bandwidthPipelineLayout,
                .shaderStage = { .shaderModule = shader },
        });
        m_bandwidthBindGroup = m_device.createBindGroup(BindGroupOptions{
                .layout = m_bandwidthBindGroupLayout,
                .resources = {
                        { .binding = 0, .resource = StorageBufferBinding{ .buffer = m_srcBuffer } },
                        { .binding = 1, .resource = StorageBufferBinding{ .buffer = m_dstBuffer } },
                },
        });
    }

    // ALU: single output buffer
    {
        m_aluBindGroupLayout = m_device.createBindGroupLayout(BindGroupLayoutOptions{
                .bindings = {
                        { .binding = 0, .resourceType = ResourceBindingType::StorageBuffer, .shaderStages = ShaderStageFlagBits::ComputeBit },
                },
        });
        m_aluPushConstantRange = PushConstantRange{
            .offset = 0,
            .size = sizeof(AluPushConstants),
            .shaderStages = ShaderStageFlagBits::ComputeBit,
        };
        m_aluPipelineLayout = m_device.createPipelineLayout(PipelineLayoutOptions{
                .bindGroupLayouts = { m_aluBindGroupLayout },
                .pushConstantRanges = { m_aluPushConstantRange },
        });
        const ShaderModule shader = loadShader(m_device, "alu.comp.spv");
        if (!shader.isValid())
            return false;
        m_aluPipeline = m_device.createComputePipeline(ComputePipelineOptions{
                .layout = m_aluPipelineLayout,
                .shaderStage = { .shaderModule = shader },
        });
        m_aluBindGroup = m_device.createBindGroup(BindGroupOptions{
                .layout = m_aluBindGroupLayout,
                .resources = {
                        { .binding = 0, .resource = StorageBufferBinding{ .buffer = m_aluOutputBuffer } },
                },
        });
    }

    return true;
}

bool GpuBenchmark::initializeFillRateResources()
{
    m_fillRateTarget = m_device.createTexture(TextureOptions{
            .label = "FillRateTarget",
            .type = TextureType::TextureType2D,
            .format = FILL_RATE_FORMAT,
            .extent = { FILL_RATE_SIZE, FILL_RATE_SIZE, 1 },
            .mipLevels = 1,
            .usage = TextureUsageFlagBits::ColorAttachmentBit,
            .memoryUsage = MemoryUsage::GpuOnly,
    });
    m_fillRateTargetView = m_fillRateTarget.createView();

    m_fillRatePipelineLayout = m_device.createPipelineLayout(PipelineLayoutOptions{});

    const ShaderModule vertexShader = loadShader(m_device, "fillrate.vert.spv");
    const ShaderModule fragmentShader = loadShader(m_device, "fillrate.frag.spv");
    if (!vertexShader.isValid() || !fragmentShader.isValid())
        return false;

    // Additive blending forces a read-modify-write per fragment and prevents
    // tile-based GPUs from discarding the hidden layers (HSR / FPK), so we
    // measure real blended fill rate.
    const BlendComponent additive{
        .operation = BlendOperation::Add,
        .srcFactor = BlendFactor::One,
        .dstFactor = BlendFactor::One,
    };

    m_fillRatePipeline = m_device.createGraphicsPipeline(GraphicsPipelineOptions{
            .label = "FillRate",
            .shaderStages = {
                    { .shaderModule = vertexShader, .stage = ShaderStageFlagBits::VertexBit },
                    { .shaderModule = fragmentShader, .stage = ShaderStageFlagBits::FragmentBit },
            },
            .layout = m_fillRatePipelineLayout,
            .vertex = {},
            .renderTargets = {
                    {
                            .format = FILL_RATE_FORMAT,
                            .blending = { .blendingEnabled = true, .color = additive, .alpha = additive },
                    },
            },
            .depthStencil = {
                    .format = Format::UNDEFINED,
                    .depthTestEnabled = false,
            },
            .primitive = {
                    .cullMode = CullModeFlagBits::None,
            },
    });

    return true;
}

std::vector<GpuBenchmark::Benchmark> GpuBenchmark::createBenchmarks()
{
    std::vector<Benchmark> benchmarks;

    // Bytes moved = one read + one write of the whole buffer
    const double bytesMoved = 2.0 * double(m_bufferSize);

    // Buffer Copy benchmark (no pipeline)
    benchmarks.push_back(Benchmark{
            .name = "buffer_copy",
            .unit = "GB/s",
            .unitDivisor = 1.0e9,
            .workPerIteration = bytesMoved,
            .record = [this](CommandRecorder &recorder) {
                recorder.copyBuffer(BufferCopy{ .src = m_srcBuffer, .dst = m_dstBuffer, .byteSize = m_bufferSize });
            },
    });

    // Buffer Copy benchmark (compute shader)
    benchmarks.push_back(Benchmark{
            .name = "compute_bandwidth",
            .unit = "GB/s",
            .unitDivisor = 1.0e9,
            .workPerIteration = bytesMoved,
            .record = [this](CommandRecorder &recorder) {
                const uint32_t elementCount = static_cast<uint32_t>(m_bufferSize / (4 * sizeof(float)));
                const uint32_t maxGroups = std::min(BANDWIDTH_MAX_WORKGROUP_COUNT,
                                                    m_adapter->properties().limits.maxComputeWorkGroupCount[0]);
                const uint32_t groups = std::min(maxGroups, (elementCount + BANDWIDTH_WORKGROUP_SIZE - 1) / BANDWIDTH_WORKGROUP_SIZE);
                const BandwidthPushConstants pc{ .elementCount = elementCount, .scale = 1.0001f };

                ComputePassCommandRecorder pass = recorder.beginComputePass();
                pass.setPipeline(m_bandwidthPipeline);
                pass.setBindGroup(0, m_bandwidthBindGroup);
                pass.pushConstant(m_bandwidthPushConstantRange, &pc);
                pass.dispatchCompute(ComputeCommand{ .workGroupX = groups });
                pass.end();
            },
    });

    // ALU benchmark (compute shader)
    benchmarks.push_back(Benchmark{
            .name = "compute_alu_fp32",
            .unit = "TFLOPS",
            .unitDivisor = 1.0e12,
            .workPerIteration = double(ALU_WORKGROUP_COUNT) * ALU_WORKGROUP_SIZE * ALU_ITERATIONS * ALU_FLOPS_PER_ITERATION,
            .record = [this](CommandRecorder &recorder) {
                const AluPushConstants pc{ .iterations = ALU_ITERATIONS, .mulValue = 0.9999f, .addValue = 1.0e-4f };

                ComputePassCommandRecorder pass = recorder.beginComputePass();
                pass.setPipeline(m_aluPipeline);
                pass.setBindGroup(0, m_aluBindGroup);
                pass.pushConstant(m_aluPushConstantRange, &pc);
                pass.dispatchCompute(ComputeCommand{ .workGroupX = ALU_WORKGROUP_COUNT });
                pass.end();
            },
    });

    // fragment fill rate benchmark
    benchmarks.push_back(Benchmark{
            .name = "fill_rate_blend",
            .unit = "Gpix/s",
            .unitDivisor = 1.0e9,
            .workPerIteration = double(FILL_RATE_SIZE) * FILL_RATE_SIZE * FILL_RATE_LAYERS,
            .record = [this](CommandRecorder &recorder) {
                RenderPassCommandRecorder pass = recorder.beginRenderPass(RenderPassCommandRecorderOptions{
                        .colorAttachments = {
                                { .view = m_fillRateTargetView, .clearValue = { 0.0f, 0.0f, 0.0f, 0.0f } },
                        },
                });
                pass.setPipeline(m_fillRatePipeline);
                pass.draw(DrawCommand{ .vertexCount = 3, .instanceCount = FILL_RATE_LAYERS });
                pass.end();
            },
    });

    return benchmarks;
}

std::optional<double> GpuBenchmark::timeOnce(const Benchmark &benchmark)
{
    CommandRecorder recorder = m_device.createCommandRecorder();

    // Make sure work from the previous iteration is fully visible before we
    // start; this sits before the first timestamp so it is not measured.
    recorder.memoryBarrier(MemoryBarrierOptions{
            .srcStages = PipelineStageFlagBit::AllCommandsBit,
            .dstStages = PipelineStageFlagBit::AllCommandsBit,
            .memoryBarriers = {
                    { .srcMask = AccessFlagBit::MemoryWriteBit, .dstMask = AccessFlagBit::MemoryReadBit | AccessFlagBit::MemoryWriteBit },
            },
    });

    TimestampQueryRecorder timestamps = recorder.beginTimestampRecording(TimestampQueryRecorderOptions{ .queryCount = 2 });
    timestamps.writeTimestamp(PipelineStageFlagBit::TopOfPipeBit);
    benchmark.record(recorder);
    timestamps.writeTimestamp(PipelineStageFlagBit::BottomOfPipeBit);

    CommandBuffer commandBuffer = recorder.finish();

    m_fence.reset();
    m_queue.submit(SubmitOptions{
            .commandBuffers = { commandBuffer },
            .signalFence = m_fence,
    });
    m_fence.wait();

    // Return nullopt if unable to gather timestamps
    const std::vector<uint64_t> results = timestamps.queryResults();
    if (results.size() != 2)
        return std::nullopt;

    const uint32_t validBits = m_queue.timestampValidBits();
    const uint64_t mask = validBits >= 64 ? ~0ull : ((1ull << validBits) - 1);
    const uint64_t ticks = (results[1] - results[0]) & mask;
    return double(ticks) * double(timestamps.timestampPeriod()) * 1.0e-6; // ns -> ms
}

std::optional<BenchmarkResult> GpuBenchmark::runBenchmark(const Benchmark &benchmark)
{
    // Can return nullopt if failing to capture timestamps

    // Warmup
    for (uint32_t i = 0; i < WARMUP_ITERATIONS; ++i) {
        if (!timeOnce(benchmark))
            return std::nullopt;
    }

    // Benchmark Iterations
    BenchmarkResult result{
        .name = benchmark.name,
        .unit = benchmark.unit,
        .workPerIteration = benchmark.workPerIteration,
        .unitDivisor = benchmark.unitDivisor,
    };
    result.samplesMs.reserve(ITERATIONS);

    for (uint32_t i = 0; i < ITERATIONS; ++i) {
        const auto ms = timeOnce(benchmark);
        if (!ms)
            return std::nullopt;
        result.samplesMs.push_back(*ms);
    }

    // Sort in ascending order so that means / p95 ... can easily access the right entry
    std::ranges::sort(result.samplesMs);
    return result;
}

void GpuBenchmark::printAdapterInfo() const
{
    const AdapterProperties &props = m_adapter->properties();
    SPDLOG_INFO("Adapter:          {} ({})", props.deviceName, adapterDeviceTypeToString(props.deviceType));
    SPDLOG_INFO("Vulkan API:       {}", versionToString(props.apiVersion));
    SPDLOG_INFO("Driver version:   0x{:08x}", props.driverVersion);
    SPDLOG_INFO("Timestamp period: {} ns, {} valid bits", props.limits.timestampPeriod, m_queue.timestampValidBits());
    SPDLOG_INFO("Buffer size:      {:.1f} MiB", double(m_bufferSize) / (1024.0 * 1024.0));
    SPDLOG_INFO("Iterations:       {} (+{} warm-up)", ITERATIONS, WARMUP_ITERATIONS);
}

void GpuBenchmark::printResults(const std::vector<BenchmarkResult> &results) const
{
    // :<N left aligned, padded to N chars
    // :>N right aligned padded to N chars
    SPDLOG_INFO("{:<20} {:>10} {:>10} {:>10} {:>10}   {:>16} {:>16}",
                "benchmark", "median ms", "min ms", "p95 ms", "stddev", "median", "best");
    SPDLOG_INFO("{}", std::string(100, '-'));
    for (const BenchmarkResult &r : results) {
        SPDLOG_INFO("{:<20} {:>10.3f} {:>10.3f} {:>10.3f} {:>10.3f}   {:>9.2f} {:<6} {:>9.2f} {:<6}",
                    r.name, r.medianMs(), r.minMs(), r.p95Ms(), r.stddevMs(),
                    r.throughput(r.medianMs()), r.unit, r.throughput(r.minMs()), r.unit);
    }
}
