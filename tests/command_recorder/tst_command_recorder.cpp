/*
  This file is part of KDGpu.

  SPDX-FileCopyrightText: 2023 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>

  SPDX-License-Identifier: MIT

  Contact KDAB at <info@kdab.com> for commercial licensing options.
*/

#include <KDGpu/command_recorder.h>
#include <KDGpu/device.h>
#include <KDGpu/instance.h>
#include <KDGpu/buffer_options.h>
#include <KDGpu/buffer.h>
#include <KDGpu/texture_options.h>
#include <KDGpu/texture.h>
#include <KDGpu/queue.h>
#include <KDGpu/vulkan/vulkan_graphics_api.h>
#include <KDGpu/vulkan/vulkan_handle_validation.h>
#include <KDGpu/vulkan/vulkan_resource_manager.h>

#include <algorithm>
#include <cstring>
#include <type_traits>

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

using namespace KDGpu;

namespace {
inline std::string assetPath()
{
#if defined(KDGPU_ASSET_PATH)
    return KDGPU_ASSET_PATH;
#else
    return "";
#endif
}

std::vector<uint8_t> readbackTextureLayer(Device &device, Queue &queue, const Handle<Texture_t> &texture,
                                          TextureLayout currentLayout, uint32_t layer, const Extent3D &extent)
{
    const DeviceSize byteSize = extent.width * extent.height * 4;
    Buffer readbackBuffer = device.createBuffer(BufferOptions{
            .size = byteSize,
            .usage = BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuToCpu,
    });

    CommandRecorder recorder = device.createCommandRecorder();
    recorder.textureMemoryBarrier(TextureMemoryBarrierOptions{
            .srcStages = PipelineStageFlagBit::AllCommandsBit,
            .srcMask = AccessFlagBit::MemoryWriteBit,
            .dstStages = PipelineStageFlagBit::TransferBit,
            .dstMask = AccessFlagBit::TransferReadBit,
            .oldLayout = currentLayout,
            .newLayout = TextureLayout::TransferSrcOptimal,
            .texture = texture,
            .range = { .aspectMask = TextureAspectFlagBits::ColorBit, .baseArrayLayer = layer, .layerCount = 1 },
    });
    recorder.copyTextureToBuffer(TextureToBufferCopy{
            .srcTexture = texture,
            .srcTextureLayout = TextureLayout::TransferSrcOptimal,
            .dstBuffer = readbackBuffer,
            .regions = { BufferTextureCopyRegion{
                    .textureSubResource = { .aspectMask = TextureAspectFlagBits::ColorBit, .baseArrayLayer = layer },
                    .textureExtent = extent,
            } },
    });
    recorder.bufferMemoryBarrier(BufferMemoryBarrierOptions{
            .srcStages = PipelineStageFlagBit::TransferBit,
            .srcMask = AccessFlagBit::TransferWriteBit,
            .dstStages = PipelineStageFlagBit::HostBit,
            .dstMask = AccessFlagBit::HostReadBit,
            .buffer = readbackBuffer,
    });
    CommandBuffer commandBuffer = recorder.finish();
    queue.submit({ .commandBuffers = { commandBuffer } });
    queue.waitUntilIdle();

    std::vector<uint8_t> data(byteSize);
    std::memcpy(data.data(), readbackBuffer.map(), byteSize);
    readbackBuffer.unmap();
    return data;
}

bool allBytesEqual(const std::vector<uint8_t> &data, uint8_t value)
{
    return std::ranges::all_of(data, [value](uint8_t v) { return v == value; });
}
} // namespace

TEST_CASE("CommandRecorder")
{
    std::unique_ptr<GraphicsApi> api = std::make_unique<VulkanGraphicsApi>();
    Instance instance = api->createInstance(InstanceOptions{
            .applicationName = "CommandRecorder",
            .applicationVersion = KDGPU_MAKE_API_VERSION(0, 1, 0, 0) });

    Adapter *transferAdapter = nullptr;
    // Select Adapter that supports Transfers
    for (auto &adapter : instance.adapters()) {
        const auto &queueTypes = adapter->queueTypes();
        for (const auto &queueType : queueTypes) {
            const bool hasTransfer = queueType.supportsFeature(QueueFlags(QueueFlagBits::TransferBit));
            if (hasTransfer) {
                transferAdapter = adapter;
                break;
            }
        }
    }
    REQUIRE(transferAdapter);
    REQUIRE(transferAdapter->isValid());

    Device device = transferAdapter->createDevice();

    Queue transferQueue;
    Queue graphicsQueue;
    const auto &queues = device.queues();
    for (const auto &q : queues) {
        if (q.flags() | QueueFlags(QueueFlagBits::TransferBit))
            transferQueue = q;
        if (q.flags() | QueueFlags(QueueFlagBits::GraphicsBit))
            graphicsQueue = q;
        if (transferQueue.isValid() && graphicsQueue.isValid())
            break;
    }

    REQUIRE(device.isValid());
    REQUIRE(transferQueue.isValid());
    REQUIRE(graphicsQueue.isValid());

    SUBCASE("A default constructed CommandRecorder is invalid")
    {
        REQUIRE(!std::is_default_constructible<CommandRecorder>::value);
        REQUIRE(!std::is_trivially_default_constructible<CommandRecorder>::value);
    }

    SUBCASE("A constructed ComputePipeline from a Vulkan API")
    {
        // GIVEN
        CommandRecorder c = device.createCommandRecorder();

        // THEN
        CHECK(c.isValid());
    }

    SUBCASE("Move constructor & move assignment")
    {
        // GIVEN
        CommandRecorder c1 = device.createCommandRecorder();
        REQUIRE(c1.isValid());

        // WHEN
        CommandRecorder c2(std::move(c1));

        // THEN
        CHECK(!c1.isValid());
        CHECK(c2.isValid());

        // WHEN
        CommandRecorder c3 = device.createCommandRecorder();
        const auto c2Handle = c2.handle();
        c3 = std::move(c2);

        // THEN
        CHECK(!c2.isValid());
        CHECK(c3.isValid());
        CHECK(c3.handle() == c2Handle);
    }

    SUBCASE("Buffer Copies No Barriers")
    {
        // GIVEN
        const BufferOptions cpuGpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit,
            .memoryUsage = MemoryUsage::CpuToGpu
        };
        const BufferOptions gpuGpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuOnly
        };
        const BufferOptions gpuCpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuToCpu
        };

        // WHEN
        const float initialData[] = { 1.0f, 2.0f, 3.0f, 4.0f };
        Buffer cpuToGpu = device.createBuffer(cpuGpuBufferOptions, initialData);
        Buffer gpuToGpu = device.createBuffer(gpuGpuBufferOptions);
        Buffer gpuToCpu = device.createBuffer(gpuCpuBufferOptions);

        // THEN
        CHECK(cpuToGpu.isValid());
        CHECK(gpuToGpu.isValid());
        CHECK(gpuToCpu.isValid());

        {
            // WHEN
            const float *m = reinterpret_cast<const float *>(cpuToGpu.map());

            // THEN
            CHECK(m != nullptr);
            CHECK(m[0] == initialData[0]);
            CHECK(m[1] == initialData[1]);
            CHECK(m[2] == initialData[2]);
            CHECK(m[3] == initialData[3]);

            // WHEN
            cpuToGpu.unmap();
        }

        // WHEN
        {
            CommandRecorder c = device.createCommandRecorder();

            // Copy cpuGpu[2], cpuGpu[3] -> gpuGpu[0], gpuGpu[1]
            c.copyBuffer(BufferCopy{
                    .src = cpuToGpu,
                    .srcOffset = 2 * sizeof(float),
                    .dst = gpuToGpu,
                    .dstOffset = 0,
                    .byteSize = 2 * sizeof(float) });

            auto commandBuffer = c.finish();

            transferQueue.submit(SubmitOptions{
                    .commandBuffers = { commandBuffer } });

            device.waitUntilIdle();
        }

        {
            CommandRecorder c = device.createCommandRecorder();

            // Copy cpuGpu[0], cpuGpu[1] -> gpuGpu[2], gpuGpu[3]
            c.copyBuffer(BufferCopy{
                    .src = cpuToGpu,
                    .srcOffset = 0,
                    .dst = gpuToGpu,
                    .dstOffset = 2 * sizeof(float),
                    .byteSize = 2 * sizeof(float) });

            auto commandBuffer = c.finish();

            transferQueue.submit(SubmitOptions{
                    .commandBuffers = { commandBuffer } });

            device.waitUntilIdle();
        }

        {
            CommandRecorder c = device.createCommandRecorder();

            // Copy gpuGpu to gpuCpu
            c.copyBuffer(BufferCopy{
                    .src = gpuToGpu,
                    .srcOffset = 0,
                    .dst = gpuToCpu,
                    .dstOffset = 0,
                    .byteSize = 4 * sizeof(float) });

            auto commandBuffer = c.finish();

            transferQueue.submit(SubmitOptions{
                    .commandBuffers = { commandBuffer } });

            device.waitUntilIdle();
        }

        // THEN
        {
            // WHEN
            const float *m = reinterpret_cast<const float *>(gpuToCpu.map());

            // THEN
            CHECK(m != nullptr);
            CHECK(m[0] == initialData[2]);
            CHECK(m[1] == initialData[3]);
            CHECK(m[2] == initialData[0]);
            CHECK(m[3] == initialData[1]);

            // WHEN
            gpuToCpu.unmap();
        }
    }

    SUBCASE("Buffer Copies Barriers")
    {
        // GIVEN
        const BufferOptions cpuGpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit,
            .memoryUsage = MemoryUsage::CpuToGpu
        };
        const BufferOptions gpuGpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuOnly
        };
        const BufferOptions gpuCpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuToCpu
        };

        // WHEN
        const float initialData[] = { 1.0f, 2.0f, 3.0f, 4.0f };
        Buffer cpuToGpu = device.createBuffer(cpuGpuBufferOptions, initialData);
        Buffer gpuToGpu = device.createBuffer(gpuGpuBufferOptions);
        Buffer gpuToCpu = device.createBuffer(gpuCpuBufferOptions);

        // THEN
        CHECK(cpuToGpu.isValid());
        CHECK(gpuToGpu.isValid());
        CHECK(gpuToCpu.isValid());

        {
            // WHEN
            const float *m = reinterpret_cast<const float *>(cpuToGpu.map());

            // THEN
            CHECK(m != nullptr);
            CHECK(m[0] == initialData[0]);
            CHECK(m[1] == initialData[1]);
            CHECK(m[2] == initialData[2]);
            CHECK(m[3] == initialData[3]);

            // WHEN
            cpuToGpu.unmap();
        }

        // WHEN
        CommandRecorder c = device.createCommandRecorder();

        // Copy cpuGpu[2], cpuGpu[3] -> gpuGpu[0], gpuGpu[1]
        c.copyBuffer(BufferCopy{
                .src = cpuToGpu,
                .srcOffset = 2 * sizeof(float),
                .dst = gpuToGpu,
                .dstOffset = 0,
                .byteSize = 2 * sizeof(float) });

        // Copy cpuGpu[0], cpuGpu[1] -> gpuGpu[2], gpuGpu[3]
        c.copyBuffer(BufferCopy{
                .src = cpuToGpu,
                .srcOffset = 0,
                .dst = gpuToGpu,
                .dstOffset = 2 * sizeof(float),
                .byteSize = 2 * sizeof(float) });

        // Memory Barrier to ensure all writes to gpuToGpu are completed before
        // commands to follow are executed
        // clang-format off
        c.memoryBarrier(MemoryBarrierOptions {
                .srcStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                .memoryBarriers = {
                            {
                                .srcMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit),
                                .dstMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit)
                            }
                }
        });
        // clang-format on

        // Copy gpuGpu to gpuCpu
        c.copyBuffer(BufferCopy{
                .src = gpuToGpu,
                .srcOffset = 0,
                .dst = gpuToCpu,
                .dstOffset = 0,
                .byteSize = 4 * sizeof(float) });

        auto commandBuffer = c.finish();

        transferQueue.submit(SubmitOptions{
                .commandBuffers = { commandBuffer } });

        device.waitUntilIdle();

        // THEN
        {
            // WHEN
            const float *m = reinterpret_cast<const float *>(gpuToCpu.map());

            // THEN
            CHECK(m != nullptr);
            CHECK(m[0] == initialData[2]);
            CHECK(m[1] == initialData[3]);
            CHECK(m[2] == initialData[0]);
            CHECK(m[3] == initialData[1]);

            // WHEN
            gpuToCpu.unmap();
        }
    }

    SUBCASE("Execute Secondary Command Buffer")
    {
        // GIVEN
        const BufferOptions cpuGpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit,
            .memoryUsage = MemoryUsage::CpuToGpu
        };
        const BufferOptions gpuCpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuToCpu
        };
        const float initialData[] = { 1.0f, 2.0f, 3.0f, 4.0f };
        Buffer cpuToGpu = device.createBuffer(cpuGpuBufferOptions, initialData);
        Buffer gpuToCpu = device.createBuffer(gpuCpuBufferOptions);

        CHECK(cpuToGpu.isValid());
        CHECK(gpuToCpu.isValid());

        CommandRecorder primaryCommandRecorder = device.createCommandRecorder();

        // WHEN

        // 1) Record Commands Into a secondary CommandBuffer
        CommandRecorder secondaryCommandRecorder = device.createCommandRecorder(CommandRecorderOptions{ .level = CommandBufferLevel::Secondary });

        secondaryCommandRecorder.copyBuffer(BufferCopy{
                .src = cpuToGpu,
                .srcOffset = 0,
                .dst = gpuToCpu,
                .dstOffset = 0,
                .byteSize = 4 * sizeof(float) });

        CommandBuffer secondaryCommandBuffer = secondaryCommandRecorder.finish();

        // 2) Execute SecondaryCommand Buffer on Primary CommandBuffer
        primaryCommandRecorder.executeSecondaryCommandBuffer(secondaryCommandBuffer);

        // 3) Submit Primary Command Buffer and Wait for Completion
        CommandBuffer primaryCommandBuffer = primaryCommandRecorder.finish();

        transferQueue.submit(SubmitOptions{
                .commandBuffers = { primaryCommandBuffer } });

        device.waitUntilIdle();

        // THEN
        const float *m = reinterpret_cast<const float *>(gpuToCpu.map());

        CHECK(m != nullptr);
        CHECK(m[0] == initialData[0]);
        CHECK(m[1] == initialData[1]);
        CHECK(m[2] == initialData[2]);
        CHECK(m[3] == initialData[3]);

        gpuToCpu.unmap();
    }

    SUBCASE("Blit Texture")
    {
        // GIVEN
        const TextureOptions textureOptions = {
            .type = TextureType::TextureType2D,
            .format = Format::R8G8B8A8_SNORM,
            .extent = { 512, 512, 1 },
            .mipLevels = 2,
            .usage = TextureUsageFlagBits::TransferSrcBit | TextureUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuOnly,
            .initialLayout = TextureLayout::Undefined,
        };
        Texture t = device.createTexture(textureOptions);

        // WEN
        CommandRecorder primaryCommandRecorder = device.createCommandRecorder();

        // Transition base miplevel to TransferSrcOptimal
        primaryCommandRecorder.textureMemoryBarrier(TextureMemoryBarrierOptions{
                .srcStages = PipelineStageFlagBit::TransferBit,
                .srcMask = AccessFlagBit::None,
                .dstStages = PipelineStageFlagBit::TransferBit,
                .dstMask = AccessFlagBit::TransferReadBit,
                .oldLayout = TextureLayout::Undefined,
                .newLayout = TextureLayout::TransferSrcOptimal,
                .texture = t,
                .range = {
                        .aspectMask = TextureAspectFlagBits::ColorBit,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                },
        });

        // Transition first miplevel to TransforDstOptimal
        primaryCommandRecorder.textureMemoryBarrier(TextureMemoryBarrierOptions{
                .srcStages = PipelineStageFlagBit::TransferBit,
                .srcMask = AccessFlagBit::None,
                .dstStages = PipelineStageFlagBit::TransferBit,
                .dstMask = AccessFlagBit::TransferWriteBit,
                .oldLayout = TextureLayout::Undefined,
                .newLayout = TextureLayout::TransferDstOptimal,
                .texture = t,
                .range = {
                        .aspectMask = TextureAspectFlagBits::ColorBit,
                        .baseMipLevel = 1,
                        .levelCount = 1,
                },
        });

        primaryCommandRecorder.blitTexture(TextureBlitOptions{
                .srcTexture = t,
                .srcLayout = TextureLayout::TransferSrcOptimal,
                .dstTexture = t,
                .dstLayout = TextureLayout::TransferDstOptimal,
                .regions = {
                        {
                                .srcSubresource = {
                                        .aspectMask = TextureAspectFlagBits::ColorBit,
                                        .mipLevel = 0,
                                },
                                .srcOffset = {
                                        .x = 0,
                                        .y = 0,
                                        .z = 0,
                                },
                                .srcExtent = {
                                        .width = 512,
                                        .height = 512,
                                        .depth = 1,
                                },
                                .dstSubresource = {
                                        .aspectMask = TextureAspectFlagBits::ColorBit,
                                        .mipLevel = 1,
                                },
                                .dstOffset = {
                                        .x = 0,
                                        .y = 0,
                                        .z = 0,
                                },
                                .dstExtent = {
                                        .width = 256,
                                        .height = 256,
                                        .depth = 1,
                                },
                        },
                },
                .scalingFilter = FilterMode::Nearest,
        });

        auto commandBuffer = primaryCommandRecorder.finish();

        transferQueue.submit(SubmitOptions{
                .commandBuffers = { commandBuffer } });

        device.waitUntilIdle();

        // THEN -> Shouldn't log validation errors
    }

    SUBCASE("Resolve Texture")
    {
        // GIVEN
        Texture tMSAA = device.createTexture(TextureOptions{
                .type = TextureType::TextureType2D,
                .format = Format::R8G8B8A8_SNORM,
                .extent = { 512, 512, 1 },
                .mipLevels = 1,
                .samples = SampleCountFlagBits::Samples4Bit,
                .usage = TextureUsageFlagBits::TransferSrcBit | TextureUsageFlagBits::TransferDstBit,
                .memoryUsage = MemoryUsage::GpuOnly,
                .initialLayout = TextureLayout::Undefined,
        });
        Texture tResolve = device.createTexture(TextureOptions{
                .type = TextureType::TextureType2D,
                .format = Format::R8G8B8A8_SNORM,
                .extent = { 512, 512, 1 },
                .mipLevels = 1,
                .samples = SampleCountFlagBits::Samples1Bit,
                .usage = TextureUsageFlagBits::TransferSrcBit | TextureUsageFlagBits::TransferDstBit,
                .memoryUsage = MemoryUsage::GpuOnly,
                .initialLayout = TextureLayout::Undefined,
        });

        // WEN
        CommandRecorder primaryCommandRecorder = device.createCommandRecorder();

        // Transition tMSAA to TransferSrcOptimal
        primaryCommandRecorder.textureMemoryBarrier(TextureMemoryBarrierOptions{
                .srcStages = PipelineStageFlagBit::TransferBit,
                .srcMask = AccessFlagBit::None,
                .dstStages = PipelineStageFlagBit::TransferBit,
                .dstMask = AccessFlagBit::TransferReadBit,
                .oldLayout = TextureLayout::Undefined,
                .newLayout = TextureLayout::TransferSrcOptimal,
                .texture = tMSAA,
                .range = {
                        .aspectMask = TextureAspectFlagBits::ColorBit,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                },
        });

        // Transition tResolve TransforDstOptimal
        primaryCommandRecorder.textureMemoryBarrier(TextureMemoryBarrierOptions{
                .srcStages = PipelineStageFlagBit::TransferBit,
                .srcMask = AccessFlagBit::None,
                .dstStages = PipelineStageFlagBit::TransferBit,
                .dstMask = AccessFlagBit::TransferWriteBit,
                .oldLayout = TextureLayout::Undefined,
                .newLayout = TextureLayout::TransferDstOptimal,
                .texture = tResolve,
                .range = {
                        .aspectMask = TextureAspectFlagBits::ColorBit,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                },
        });

        primaryCommandRecorder.resolveTexture(TextureResolveOptions{
                .srcTexture = tMSAA,
                .srcLayout = TextureLayout::TransferSrcOptimal,
                .dstTexture = tResolve,
                .dstLayout = TextureLayout::TransferDstOptimal,
                .regions = {
                        {
                                .srcSubresource = {
                                        .aspectMask = TextureAspectFlagBits::ColorBit,
                                        .mipLevel = 0,
                                },
                                .srcOffset = {
                                        .x = 0,
                                        .y = 0,
                                        .z = 0,
                                },
                                .dstSubresource = {
                                        .aspectMask = TextureAspectFlagBits::ColorBit,
                                        .mipLevel = 0,
                                },
                                .dstOffset = {
                                        .x = 0,
                                        .y = 0,
                                        .z = 0,
                                },
                                .extent = {
                                        .width = 512,
                                        .height = 512,
                                        .depth = 1,
                                },
                        },
                },
        });

        auto commandBuffer = primaryCommandRecorder.finish();

        transferQueue.submit(SubmitOptions{
                .commandBuffers = { commandBuffer } });

        device.waitUntilIdle();

        // THEN -> Shouldn't log validation errors
    }

    SUBCASE("Buffer Updates")
    {
        // GIVEN
        const BufferOptions gpuGpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuOnly
        };
        const BufferOptions gpuCpuBufferOptions = {
            .size = 4 * sizeof(float),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuToCpu
        };

        // WHEN
        Buffer gpuToGpu = device.createBuffer(gpuGpuBufferOptions);
        Buffer gpuToCpu = device.createBuffer(gpuCpuBufferOptions);

        // THEN
        CHECK(gpuToGpu.isValid());
        CHECK(gpuToCpu.isValid());

        {
            // WHEN
            CommandRecorder c = device.createCommandRecorder();

            const float initialData[] = { 1.0f, 2.0f, 3.0f, 4.0f };

            c.updateBuffer(BufferUpdate{
                    .dstBuffer = gpuToGpu,
                    .dstOffset = 0,
                    .data = initialData,
                    .byteSize = 4 * sizeof(float),
            });

            // Barrier to ensure gpuToGpu memory operations are completed before commands that follow
            c.memoryBarrier(MemoryBarrierOptions{
                    .srcStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                    .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                    .memoryBarriers = {
                            { .srcMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit),
                              .dstMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit) } } });

            // Copy gpuGpu to gpuCpu
            c.copyBuffer(BufferCopy{
                    .src = gpuToGpu,
                    .srcOffset = 0,
                    .dst = gpuToCpu,
                    .dstOffset = 0,
                    .byteSize = 4 * sizeof(float) });

            auto commandBuffer = c.finish();

            transferQueue.submit(SubmitOptions{
                    .commandBuffers = { commandBuffer } });

            device.waitUntilIdle();

            // THEN
            const float *m = reinterpret_cast<const float *>(gpuToCpu.map());

            CHECK(m != nullptr);
            CHECK(m[0] == initialData[0]);
            CHECK(m[1] == initialData[1]);
            CHECK(m[2] == initialData[2]);
            CHECK(m[3] == initialData[3]);

            gpuToCpu.unmap();
        }

        {
            // WHEN
            CommandRecorder c = device.createCommandRecorder();

            const float existingData[] = { 1.0f, 2.0f, 3.0f, 4.0f };
            const float endData[] = { 883.0f, 1584.0f };

            c.updateBuffer(BufferUpdate{
                    .dstBuffer = gpuToGpu,
                    .dstOffset = 2 * sizeof(float),
                    .data = endData,
                    .byteSize = 2 * sizeof(float),
            });

            // Barrier to ensure gpuToGpu memory operations are completed before commands that follow
            c.memoryBarrier(MemoryBarrierOptions{
                    .srcStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                    .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                    .memoryBarriers = {
                            { .srcMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit),
                              .dstMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit) } } });

            // Copy gpuGpu to gpuCpu
            c.copyBuffer(BufferCopy{
                    .src = gpuToGpu,
                    .srcOffset = 0,
                    .dst = gpuToCpu,
                    .dstOffset = 0,
                    .byteSize = 4 * sizeof(float) });

            auto commandBuffer = c.finish();

            transferQueue.submit(SubmitOptions{
                    .commandBuffers = { commandBuffer } });

            device.waitUntilIdle();

            // THEN
            const float *m = reinterpret_cast<const float *>(gpuToCpu.map());

            CHECK(m != nullptr);
            CHECK(m[0] == existingData[0]);
            CHECK(m[1] == existingData[1]);
            CHECK(m[2] == endData[0]);
            CHECK(m[3] == endData[1]);

            gpuToCpu.unmap();
        }
    }

    SUBCASE("Clear Buffer")
    {
        // GIVEN
        const BufferOptions gpuGpuBufferOptions = {
            .size = 4 * sizeof(int),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuOnly
        };
        const BufferOptions gpuCpuBufferOptions = {
            .size = 4 * sizeof(int),
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuToCpu
        };

        // WHEN
        Buffer gpuToGpu = device.createBuffer(gpuGpuBufferOptions);
        Buffer gpuToCpu = device.createBuffer(gpuCpuBufferOptions);

        // THEN
        CHECK(gpuToGpu.isValid());
        CHECK(gpuToCpu.isValid());

        {
            // WHEN
            CommandRecorder c = device.createCommandRecorder();

            c.clearBuffer(BufferClear{
                    .dstBuffer = gpuToGpu,
                    .dstOffset = 0,
                    .byteSize = 4 * sizeof(int),
                    .clearValue = 883,
            });

            // Barrier to ensure gpuToGpu memory operations are completed before commands that follow
            c.memoryBarrier(MemoryBarrierOptions{
                    .srcStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                    .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                    .memoryBarriers = {
                            { .srcMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit),
                              .dstMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit) } } });

            // Copy gpuGpu to gpuCpu
            c.copyBuffer(BufferCopy{
                    .src = gpuToGpu,
                    .srcOffset = 0,
                    .dst = gpuToCpu,
                    .dstOffset = 0,
                    .byteSize = 4 * sizeof(int) });

            auto commandBuffer = c.finish();

            transferQueue.submit(SubmitOptions{
                    .commandBuffers = { commandBuffer } });

            device.waitUntilIdle();

            // THEN
            const int *m = reinterpret_cast<const int *>(gpuToCpu.map());

            CHECK(m != nullptr);
            CHECK(m[0] == 883);
            CHECK(m[1] == 883);
            CHECK(m[2] == 883);
            CHECK(m[3] == 883);

            gpuToCpu.unmap();
        }

        {
            // WHEN
            CommandRecorder c = device.createCommandRecorder();

            c.clearBuffer(BufferClear{
                    .dstBuffer = gpuToGpu,
                    .dstOffset = 2 * sizeof(int),
                    .byteSize = 2 * sizeof(int),
                    .clearValue = 1584,
            });

            // Barrier to ensure gpuToGpu memory operations are completed before commands that follow
            c.memoryBarrier(MemoryBarrierOptions{
                    .srcStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                    .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
                    .memoryBarriers = {
                            { .srcMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit),
                              .dstMask = AccessFlags(AccessFlagBit::TransferReadBit) | AccessFlags(AccessFlagBit::TransferWriteBit) } } });

            // Copy gpuGpu to gpuCpu
            c.copyBuffer(BufferCopy{
                    .src = gpuToGpu,
                    .srcOffset = 0,
                    .dst = gpuToCpu,
                    .dstOffset = 0,
                    .byteSize = 4 * sizeof(int) });

            auto commandBuffer = c.finish();

            transferQueue.submit(SubmitOptions{
                    .commandBuffers = { commandBuffer } });

            device.waitUntilIdle();

            // THEN
            const int *m = reinterpret_cast<const int *>(gpuToCpu.map());

            CHECK(m != nullptr);
            CHECK(m[0] == 883);
            CHECK(m[1] == 883);
            CHECK(m[2] == 1584);
            CHECK(m[3] == 1584);

            gpuToCpu.unmap();
        }
    }

    SUBCASE("Destruction - Going Out of Scope")
    {
        Handle<CommandRecorder_t> recorderHandle;

        {
            // WHEN
            CommandRecorder commandRecorder = device.createCommandRecorder();
            recorderHandle = commandRecorder.handle();

            // THEN
            CHECK(commandRecorder.isValid());
            CHECK(recorderHandle.isValid());
            CHECK(api->resourceManager()->getCommandRecorder(recorderHandle) != nullptr);
        }

        // THEN
        CHECK(api->resourceManager()->getCommandRecorder(recorderHandle) == nullptr);
    }

    SUBCASE("Destruction - Move assignment")
    {
        Handle<CommandRecorder_t> recorderHandle;

        // WHEN
        CommandRecorder commandRecorder = device.createCommandRecorder();
        recorderHandle = commandRecorder.handle();

        // THEN
        CHECK(commandRecorder.isValid());
        CHECK(recorderHandle.isValid());
        CHECK(api->resourceManager()->getCommandRecorder(recorderHandle) != nullptr);

        // WHEN
        commandRecorder = device.createCommandRecorder();

        // THEN
        CHECK(api->resourceManager()->getCommandRecorder(recorderHandle) == nullptr);
    }

    SUBCASE("Clear Color Texture")
    {
        // GIVEN
        const Texture colorTexture = device.createTexture(TextureOptions{
                .type = TextureType::TextureType2D,
                .format = Format::R8G8B8A8_UNORM,
                .extent = { 256, 256, 1 },
                .mipLevels = 1,
                .samples = SampleCountFlagBits::Samples1Bit,
                .usage = TextureUsageFlagBits::ColorAttachmentBit | TextureUsageFlagBits::TransferDstBit,
                .memoryUsage = MemoryUsage::GpuOnly,
        });

        // THEN
        CHECK(colorTexture.isValid());

        // WHEN
        CommandRecorder c = device.createCommandRecorder();

        c.textureMemoryBarrier(TextureMemoryBarrierOptions{
                .srcStages = PipelineStageFlagBit::TransferBit,
                .srcMask = AccessFlagBit::None,
                .dstStages = PipelineStageFlagBit::TransferBit,
                .dstMask = AccessFlagBit::TransferWriteBit,
                .oldLayout = TextureLayout::Undefined,
                .newLayout = TextureLayout::General,
                .texture = colorTexture,
                .range = {
                        .aspectMask = TextureAspectFlagBits::ColorBit,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                },
        });

        c.clearColorTexture(ClearColorTexture{
                .texture = colorTexture,
                .layout = TextureLayout::General,
                .clearValue = ColorClearValue{ .float32 = { 1.0f, 0.0f, 0.0f, 1.0f } },
                .ranges = {
                        TextureSubresourceRange{
                                .aspectMask = TextureAspectFlagBits::ColorBit,
                                .baseMipLevel = 0,
                                .levelCount = 1,
                        },
                },
        });

        auto commandBuffer = c.finish();

        graphicsQueue.submit(SubmitOptions{
                .commandBuffers = { commandBuffer } });

        device.waitUntilIdle();

        // THEN -> No Validation Error and Doesn't crash
    }

    SUBCASE("Clear Depth Stencil Texture")
    {
        // GIVEN
        // Vulkan only requires one of these formats to support depth stencil attachments
        Format depthStencilFormat = Format::UNDEFINED;
        for (const Format format : { Format::D24_UNORM_S8_UINT, Format::D32_SFLOAT_S8_UINT }) {
            if (transferAdapter->formatProperties(format).optimalTilingFeatures & FormatFeatureFlagBit::DepthStencilAttachmentBit) {
                depthStencilFormat = format;
                break;
            }
        }
        REQUIRE(depthStencilFormat != Format::UNDEFINED);

        const Texture depthTexture = device.createTexture(TextureOptions{
                .type = TextureType::TextureType2D,
                .format = depthStencilFormat,
                .extent = { 256, 256, 1 },
                .mipLevels = 1,
                .samples = SampleCountFlagBits::Samples1Bit,
                .usage = TextureUsageFlagBits::DepthStencilAttachmentBit | TextureUsageFlagBits::TransferDstBit,
                .memoryUsage = MemoryUsage::GpuOnly,
        });

        // THEN
        REQUIRE(depthTexture.isValid());

        // WHEN
        CommandRecorder c = device.createCommandRecorder();

        c.textureMemoryBarrier(TextureMemoryBarrierOptions{
                .srcStages = PipelineStageFlagBit::TransferBit,
                .srcMask = AccessFlagBit::None,
                .dstStages = PipelineStageFlagBit::TransferBit,
                .dstMask = AccessFlagBit::TransferWriteBit,
                .oldLayout = TextureLayout::Undefined,
                .newLayout = TextureLayout::General,
                .texture = depthTexture,
                .range = {
                        .aspectMask = TextureAspectFlagBits::DepthBit | TextureAspectFlagBits::StencilBit,
                        .baseMipLevel = 0,
                        .levelCount = 1,
                },
        });

        c.clearDepthStencilTexture(ClearDepthStencilTexture{
                .texture = depthTexture,
                .layout = TextureLayout::General,
                .depthClearValue = 1.0,
                .stencilClearValue = 0,
                .ranges = {
                        TextureSubresourceRange{
                                .aspectMask = TextureAspectFlagBits::DepthBit | TextureAspectFlagBits::StencilBit,
                                .baseMipLevel = 0,
                                .levelCount = 1,
                        },
                },
        });

        auto commandBuffer = c.finish();

        graphicsQueue.submit(SubmitOptions{
                .commandBuffers = { commandBuffer } });

        device.waitUntilIdle();

        // THEN -> No Validation Error and Doesn't crash
    }

    SUBCASE("Debug Labels")
    {
        // GIVEN
        CommandRecorder c = device.createCommandRecorder();

        // WHEN
        c.beginDebugLabel(DebugLabelOptions{
                .label = "MyDebugLabel",
                .color = { 1.0f, 1.0f, 1.0f, 1.0 } });
        c.endDebugLabel();

        auto commandBuffer = c.finish();

        graphicsQueue.submit(SubmitOptions{
                .commandBuffers = { commandBuffer } });

        device.waitUntilIdle();

        // THEN -> No Validation Error and Doesn't crash
    }

    SUBCASE("Texture copies target the requested destination array layer")
    {
        // GIVEN
        constexpr Extent3D extent{ 4, 4, 1 };
        const TextureOptions arrayTextureOptions = {
            .type = TextureType::TextureType2D,
            .format = Format::R8G8B8A8_UNORM,
            .extent = extent,
            .mipLevels = 1,
            .arrayLayers = 2,
            .usage = TextureUsageFlagBits::TransferSrcBit | TextureUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuOnly,
        };

        // Destination with both layers cleared to 0
        Texture dst = device.createTexture(arrayTextureOptions);
        const std::vector<uint8_t> zeros(2 * extent.width * extent.height * 4, 0);
        graphicsQueue.waitForUploadTextureData(WaitForTextureUploadOptions{
                .destinationTexture = dst,
                .dstStages = PipelineStageFlagBit::TransferBit,
                .dstMask = AccessFlagBit::TransferWriteBit,
                .data = zeros.data(),
                .byteSize = zeros.size(),
                .oldLayout = TextureLayout::Undefined,
                .newLayout = TextureLayout::TransferDstOptimal,
                .regions = { { .textureSubResource = { .aspectMask = TextureAspectFlagBits::ColorBit, .layerCount = 2 },
                               .textureExtent = extent } },
        });

        const TextureSubresourceLayers srcLayer0{ .aspectMask = TextureAspectFlagBits::ColorBit, .baseArrayLayer = 0 };
        const TextureSubresourceLayers dstLayer1{ .aspectMask = TextureAspectFlagBits::ColorBit, .baseArrayLayer = 1 };
        CommandRecorder c = device.createCommandRecorder();

        // THEN -> Layer 1 received the data and layer 0 was left untouched
        auto submitAndCheckDestination = [&] {
            CommandBuffer commandBuffer = c.finish();
            graphicsQueue.submit(SubmitOptions{ .commandBuffers = { commandBuffer } });
            graphicsQueue.waitUntilIdle();

            CHECK(allBytesEqual(readbackTextureLayer(device, graphicsQueue, dst, TextureLayout::TransferDstOptimal, 1, extent), 0x11));
            CHECK(allBytesEqual(readbackTextureLayer(device, graphicsQueue, dst, TextureLayout::TransferDstOptimal, 0, extent), 0x00));
        };

        SUBCASE("Copy")
        {
            // GIVEN -> Source layer 0 filled with 0x11
            Texture src = device.createTexture(arrayTextureOptions);
            const std::vector<uint8_t> data(extent.width * extent.height * 4, 0x11);
            graphicsQueue.waitForUploadTextureData(WaitForTextureUploadOptions{
                    .destinationTexture = src,
                    .dstStages = PipelineStageFlagBit::TransferBit,
                    .dstMask = AccessFlagBit::TransferReadBit,
                    .data = data.data(),
                    .byteSize = data.size(),
                    .oldLayout = TextureLayout::Undefined,
                    .newLayout = TextureLayout::TransferSrcOptimal,
                    .regions = { { .textureSubResource = srcLayer0, .textureExtent = extent } },
            });

            // WHEN
            c.copyTextureToTexture(TextureToTextureCopy{
                    .srcTexture = src,
                    .srcLayout = TextureLayout::TransferSrcOptimal,
                    .dstTexture = dst,
                    .dstLayout = TextureLayout::TransferDstOptimal,
                    .regions = { { .srcSubresource = srcLayer0, .dstSubresource = dstLayer1, .extent = extent } },
            });
            submitAndCheckDestination();
        }

        SUBCASE("Blit")
        {
            // GIVEN -> Source layer 0 filled with 0x11
            Texture src = device.createTexture(arrayTextureOptions);
            const std::vector<uint8_t> data(extent.width * extent.height * 4, 0x11);
            graphicsQueue.waitForUploadTextureData(WaitForTextureUploadOptions{
                    .destinationTexture = src,
                    .dstStages = PipelineStageFlagBit::TransferBit,
                    .dstMask = AccessFlagBit::TransferReadBit,
                    .data = data.data(),
                    .byteSize = data.size(),
                    .oldLayout = TextureLayout::Undefined,
                    .newLayout = TextureLayout::TransferSrcOptimal,
                    .regions = { { .textureSubResource = srcLayer0, .textureExtent = extent } },
            });

            // WHEN
            c.blitTexture(TextureBlitOptions{
                    .srcTexture = src,
                    .srcLayout = TextureLayout::TransferSrcOptimal,
                    .dstTexture = dst,
                    .dstLayout = TextureLayout::TransferDstOptimal,
                    .regions = { {
                            .srcSubresource = srcLayer0,
                            .srcExtent = extent,
                            .dstSubresource = dstLayer1,
                            .dstExtent = extent,
                    } },
                    .scalingFilter = FilterMode::Nearest,
            });
            submitAndCheckDestination();
        }

        SUBCASE("Resolve")
        {
            // GIVEN -> Multisampled source layer 0 cleared to 0x11
            TextureOptions msaaOptions = arrayTextureOptions;
            msaaOptions.samples = SampleCountFlagBits::Samples4Bit;
            msaaOptions.usage = TextureUsageFlagBits::TransferSrcBit | TextureUsageFlagBits::TransferDstBit | TextureUsageFlagBits::ColorAttachmentBit;
            Texture src = device.createTexture(msaaOptions);

            const TextureSubresourceRange srcLayer0Range{ .aspectMask = TextureAspectFlagBits::ColorBit, .levelCount = 1, .baseArrayLayer = 0, .layerCount = 1 };
            c.textureMemoryBarrier(TextureMemoryBarrierOptions{
                    .srcStages = PipelineStageFlagBit::TopOfPipeBit,
                    .dstStages = PipelineStageFlagBit::TransferBit,
                    .dstMask = AccessFlagBit::TransferWriteBit,
                    .oldLayout = TextureLayout::Undefined,
                    .newLayout = TextureLayout::TransferDstOptimal,
                    .texture = src,
                    .range = srcLayer0Range,
            });
            c.clearColorTexture(ClearColorTexture{
                    .texture = src,
                    .layout = TextureLayout::TransferDstOptimal,
                    .clearValue = { .float32 = { 0x11 / 255.0f, 0x11 / 255.0f, 0x11 / 255.0f, 0x11 / 255.0f } }, // UNORM clears take float values
                    .ranges = { srcLayer0Range },
            });
            c.textureMemoryBarrier(TextureMemoryBarrierOptions{
                    .srcStages = PipelineStageFlagBit::TransferBit,
                    .srcMask = AccessFlagBit::TransferWriteBit,
                    .dstStages = PipelineStageFlagBit::TransferBit,
                    .dstMask = AccessFlagBit::TransferReadBit,
                    .oldLayout = TextureLayout::TransferDstOptimal,
                    .newLayout = TextureLayout::TransferSrcOptimal,
                    .texture = src,
                    .range = srcLayer0Range,
            });

            // WHEN
            c.resolveTexture(TextureResolveOptions{
                    .srcTexture = src,
                    .srcLayout = TextureLayout::TransferSrcOptimal,
                    .dstTexture = dst,
                    .dstLayout = TextureLayout::TransferDstOptimal,
                    .regions = { { .srcSubresource = srcLayer0, .dstSubresource = dstLayer1, .extent = extent } },
            });
            submitAndCheckDestination();
        }
    }

#if defined(KDGPU_HANDLE_VALIDATION)
    SUBCASE("Commands referencing destroyed resources are skipped")
    {
        // GIVEN
        const BufferOptions bufferOptions = {
            .size = 16,
            .usage = BufferUsageFlagBits::TransferSrcBit | BufferUsageFlagBits::TransferDstBit,
            .memoryUsage = MemoryUsage::GpuOnly
        };
        Buffer validBuffer = device.createBuffer(bufferOptions);
        Handle<Buffer_t> staleBufferHandle;
        {
            Buffer destroyedBuffer = device.createBuffer(bufferOptions);
            staleBufferHandle = destroyedBuffer.handle();
        }
        REQUIRE(staleBufferHandle.isValid());
        REQUIRE(api->resourceManager()->getBuffer(staleBufferHandle) == nullptr);

        CommandRecorder c = device.createCommandRecorder();

        // WHEN
        c.copyBuffer(BufferCopy{ .src = staleBufferHandle, .dst = validBuffer, .byteSize = 16 });
        c.copyBuffer(BufferCopy{ .src = validBuffer, .dst = staleBufferHandle, .byteSize = 16 });
        c.bufferMemoryBarrier(BufferMemoryBarrierOptions{
                .srcStages = PipelineStageFlagBit::TransferBit,
                .srcMask = AccessFlagBit::TransferWriteBit,
                .dstStages = PipelineStageFlagBit::TransferBit,
                .dstMask = AccessFlagBit::TransferReadBit,
                .buffer = staleBufferHandle,
        });
        auto commandBuffer = c.finish();

        // THEN -> Doesn't crash
    }
#endif
}
