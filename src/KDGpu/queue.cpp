/*
  This file is part of KDGpu.

  SPDX-FileCopyrightText: 2023 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>

  SPDX-License-Identifier: MIT

  Contact KDAB at <info@kdab.com> for commercial licensing options.
*/

#include "queue.h"

#include <KDGpu/buffer_options.h>
#include <KDGpu/command_recorder.h>
#include <KDGpu/api/graphics_api_impl.h>

#include <limits>
#include <algorithm>

namespace KDGpu {

/**
    @class SubmitOptions
    @brief Holds information required to perform a queue submission.

    @var commandBuffers holds a vector of handles to the CommandBuffer instances that needs to be submitted for execution.
    @var waitSemaphores holds a vector of handles to GpuSemaphore instances commands will have to wait for before execution begin
    @var signalSemaphores holds a vector of handles to GpuSemaphore instances that will be signalled when execution of the commands completes
    @var signalFence holds a handle to Fence instance to be signalled when execution of the commands completes

    @ingroup public
    @headerfile queue.h <KDGpu/queue.h>
    @sa KDGpu::GpuSemaphore
    @sa KDGpu::Fence
    @sa KDGpu::CommandBuffer
*/

/**
    @fn Queue::handle()
    @brief Returns the handle used to retrieve the underlying API specific Queue
    @sa ResourceManager
 */

/**
    @fn Queue::isValid()
    @brief Convenience function to check whether the Queue is actually referencing a valid API specific resource
 */
Queue::Queue() = default;

Queue::Queue(GraphicsApi *api, const Handle<Device_t> &device, const QueueDescription &description)
    : m_api(api)
    , m_device(device)
    , m_queue(description.queue)
    , m_flags(description.flags)
    , m_timestampValidBits(description.timestampValidBits)
    , m_minImageTransferGranularity(description.minImageTransferGranularity)
    , m_queueTypeIndex(description.queueTypeIndex)
{
}

Queue::~Queue()
{
}

/**
 * @brief Forces a CPU side blocking wait until all pending commands on the queue have completed their execution.
 */
void Queue::waitUntilIdle()
{
    auto *apiQueue = m_api->resourceManager()->getQueue(m_queue);
    apiQueue->waitUntilIdle();
}

/**
 * @brief Submit commands for execution based on the SubmitOptions @a options provided
 */
void Queue::submit(const SubmitOptions &options)
{
    auto *apiQueue = m_api->resourceManager()->getQueue(m_queue);
    apiQueue->submit(options);
}

/**
 * @brief Request the Queue present content to the swapchains referenced in the PresentOptions @a options
 */
PresentResult Queue::present(const PresentOptions &options)
{
    auto *apiQueue = m_api->resourceManager()->getQueue(m_queue);
    return apiQueue->present(options);
}

std::vector<PresentResult> Queue::lastPerSwapchainPresentResults() const
{
    auto *apiQueue = m_api->resourceManager()->getQueue(m_queue);
    return apiQueue->lastPerSwapchainPresentResults();
}

void Queue::waitForUploadBufferData(const WaitForBufferUploadOptions &options)
{
    // Create a staging buffer and upload initial data to it by map(), memcpy(), unmap().
    BufferOptions bufferOptions = {
        .size = options.byteSize,
        .usage = BufferUsageFlagBits::TransferSrcBit,
        .memoryUsage = MemoryUsage::CpuOnly // Use a CPU heap for the staging buffer
    };
    Buffer stagingBuffer(m_api, m_device, bufferOptions, options.data);

    const CommandRecorderOptions commandRecorderOptions = {
        .queue = m_queue
    };
    CommandRecorder commandRecorder(m_api, m_device, commandRecorderOptions);
    const BufferCopy copyCmd = {
        .src = stagingBuffer,
        .srcOffset = 0,
        .dst = options.destinationBuffer,
        .dstOffset = options.dstOffset,
        .byteSize = options.byteSize
    };

    // Barrier to make sure any prior GPU work reading the destination buffer is done before the transfer writes to it
    commandRecorder.bufferMemoryBarrier(BufferMemoryBarrierOptions{
            .srcStages = PipelineStageFlags(PipelineStageFlagBit::AllCommandsBit),
            .srcMask = AccessFlags(AccessFlagBit::MemoryWriteBit), // a read has no effect in a src mask
            .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
            .dstMask = AccessFlags(AccessFlagBit::TransferWriteBit),
            .buffer = options.destinationBuffer,
            .offset = options.dstOffset,
            .size = options.byteSize,
    });

    commandRecorder.copyBuffer(copyCmd);
    auto commandBuffer = commandRecorder.finish();

    submit({ .commandBuffers = { commandBuffer } });

    // Block until the transfer is done
    waitUntilIdle();
}

UploadStagingBuffer Queue::uploadBufferData(const BufferUploadOptions &options)
{
    // Create a staging buffer and upload initial data to it by map(), memcpy(), unmap().
    BufferOptions bufferOptions = {
        .size = options.byteSize,
        .usage = BufferUsageFlagBits::TransferSrcBit,
        .memoryUsage = MemoryUsage::CpuOnly // Use a CPU heap for the staging buffer
    };
    Buffer stagingBuffer(m_api, m_device, bufferOptions, options.data);

    const CommandRecorderOptions commandRecorderOptions = {
        .queue = m_queue
    };
    CommandRecorder commandRecorder(m_api, m_device, commandRecorderOptions);
    const BufferCopy copyCmd = {
        .src = stagingBuffer,
        .srcOffset = 0,
        .dst = options.destinationBuffer,
        .dstOffset = options.dstOffset,
        .byteSize = options.byteSize
    };

    // Barrier to make sure any prior GPU work reading the destination buffer is done before the transfer writes to it
    commandRecorder.bufferMemoryBarrier(BufferMemoryBarrierOptions{
            .srcStages = PipelineStageFlags(PipelineStageFlagBit::AllCommandsBit),
            .srcMask = AccessFlags(AccessFlagBit::MemoryWriteBit), // a read has no effect in a src mask
            .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
            .dstMask = AccessFlags(AccessFlagBit::TransferWriteBit),
            .buffer = options.destinationBuffer,
            .offset = options.dstOffset,
            .size = options.byteSize,
    });

    commandRecorder.copyBuffer(copyCmd);

    // Insert a buffer barrier
    const BufferMemoryBarrierOptions bufferBarrierOptions = {
        .srcStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
        .srcMask = AccessFlags(AccessFlagBit::TransferWriteBit),
        .dstStages = options.dstStages,
        .dstMask = options.dstMask,
        .buffer = options.destinationBuffer
    };
    commandRecorder.bufferMemoryBarrier(bufferBarrierOptions);

    auto commandBuffer = commandRecorder.finish();
    auto commandBufferHandle = commandBuffer.handle();

    // We will use a fence to know when it is safe to destroy the staging buffer
    Fence fence(m_api, m_device, FenceOptions{ .createSignalled = false });
    auto fenceHandle = fence.handle();
    UploadStagingBuffer uploadStagingBuffer{
        .fence = std::move(fence),
        .buffer = std::move(stagingBuffer),
        .commandBuffer = std::move(commandBuffer)
    };

    submit({ .commandBuffers = { commandBufferHandle },
             .signalFence = fenceHandle });

    return uploadStagingBuffer;
}

namespace {

// Compute the smallest subresource range covering all the mip levels and array layers touched by the regions
// Note that if you pass regions for say mip 0 and mip 2, mip 1 would be implicitly included as part of the range
TextureSubresourceRange createRangeFromRegions(const std::vector<BufferTextureCopyRegion> &regions)
{
    if (regions.empty())
        return TextureSubresourceRange{
            .aspectMask = TextureAspectFlagBits::ColorBit,
            .levelCount = 1,
            .layerCount = 1,
        };

    TextureAspectFlags aspectMask{ TextureAspectFlagBits::None };
    uint32_t baseMipLevel = std::numeric_limits<uint32_t>::max();
    uint32_t mipLevelEnd = 0;
    uint32_t baseArrayLayer = std::numeric_limits<uint32_t>::max();
    uint32_t arrayLayerEnd = 0;
    bool usesRemainingArrayLayers = false;

    for (const BufferTextureCopyRegion &region : regions) {
        const TextureSubresourceLayers &layers = region.textureSubResource;
        aspectMask |= layers.aspectMask;

        // Mip Levels range
        baseMipLevel = std::min(baseMipLevel, layers.mipLevel);
        mipLevelEnd = std::max(mipLevelEnd, layers.mipLevel + 1);

        // Array layer range
        baseArrayLayer = std::min(baseArrayLayer, layers.baseArrayLayer);

        // Early skip if a layer has already set that range will cover all remaining layers
        if (usesRemainingArrayLayers)
            continue;

        if (layers.layerCount == KDGpu::remainingArrayLayers)
            usesRemainingArrayLayers = true;
        else
            arrayLayerEnd = std::max(arrayLayerEnd, layers.baseArrayLayer + layers.layerCount);
    }

    return TextureSubresourceRange{
        .aspectMask = aspectMask,
        .baseMipLevel = baseMipLevel,
        .levelCount = mipLevelEnd - baseMipLevel,
        .baseArrayLayer = baseArrayLayer,
        .layerCount = usesRemainingArrayLayers ? KDGpu::remainingArrayLayers : arrayLayerEnd - baseArrayLayer,
    };
}

} // namespace

void Queue::waitForUploadTextureData(const WaitForTextureUploadOptions &options)
{
    // Create a staging buffer and upload initial data to it by map(), memcpy(), unmap().
    BufferOptions bufferOptions = {
        .size = options.byteSize,
        .usage = BufferUsageFlagBits::TransferSrcBit,
        .memoryUsage = MemoryUsage::CpuOnly // Use a CPU heap for the staging buffer
    };
    Buffer stagingBuffer{ m_api, m_device, bufferOptions, options.data };

    const CommandRecorderOptions commandRecorderOptions = {
        .queue = m_queue
    };
    CommandRecorder commandRecorder(m_api, m_device, commandRecorderOptions);

    // Find a suitable subresource we will be copying and transitioning
    const TextureSubresourceRange range = options.range.aspectMask == TextureAspectFlagBits::None ? createRangeFromRegions(options.regions) : options.range;

    // We first need to transition the texture into the TextureLayout::TransferDstOptimal layout
    const TextureMemoryBarrierOptions toTransferDstOptimal = {
        .srcStages = PipelineStageFlags(PipelineStageFlagBit::AllCommandsBit),
        .srcMask = AccessFlags(AccessFlagBit::MemoryWriteBit),
        .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
        .dstMask = AccessFlags(AccessFlagBit::TransferWriteBit),
        .oldLayout = options.oldLayout,
        .newLayout = TextureLayout::TransferDstOptimal,
        .texture = options.destinationTexture,
        .range = range
    };
    commandRecorder.textureMemoryBarrier(toTransferDstOptimal);

    // Now we perform the staging buffer to texture copy operation
    // clang-format off
    const BufferToTextureCopy copyCmd = {
        .srcBuffer = stagingBuffer,
        .dstTexture = options.destinationTexture,
        .dstTextureLayout = TextureLayout::TransferDstOptimal,
        .regions = options.regions
    };
    // clang-format on
    commandRecorder.copyBufferToTexture(copyCmd);

    // Finally, we transition the texture to the specified final layout
    const TextureMemoryBarrierOptions toFinalLayout = {
        .srcStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
        .srcMask = AccessFlags(AccessFlagBit::TransferWriteBit),
        .dstStages = options.dstStages,
        .dstMask = options.dstMask,
        .oldLayout = TextureLayout::TransferDstOptimal,
        .newLayout = options.newLayout,
        .texture = options.destinationTexture,
        .range = range
    };
    commandRecorder.textureMemoryBarrier(toFinalLayout);

    auto commandBuffer = commandRecorder.finish();
    submit({ .commandBuffers = { commandBuffer } });

    // Block until the transfer is done
    waitUntilIdle();
}

UploadStagingBuffer Queue::uploadTextureData(const TextureUploadOptions &options)
{
    // Create a staging buffer and upload initial data to it by map(), memcpy(), unmap().
    BufferOptions bufferOptions = {
        .size = options.byteSize,
        .usage = BufferUsageFlagBits::TransferSrcBit,
        .memoryUsage = MemoryUsage::CpuOnly // Use a CPU heap for the staging buffer
    };
    Buffer stagingBuffer{ m_api, m_device, bufferOptions, options.data };

    const CommandRecorderOptions commandRecorderOptions = {
        .queue = m_queue
    };
    CommandRecorder commandRecorder(m_api, m_device, commandRecorderOptions);

    // Find a suitable subresource we will be copying and transitioning
    const TextureSubresourceRange range = options.range.aspectMask == TextureAspectFlagBits::None ? createRangeFromRegions(options.regions) : options.range;

    // We first need to transition the texture into the TextureLayout::TransferDstOptimal layout
    const TextureMemoryBarrierOptions toTransferDstOptimal = {
        .srcStages = PipelineStageFlags(PipelineStageFlagBit::AllCommandsBit),
        .srcMask = AccessFlags(AccessFlagBit::MemoryWriteBit),
        .dstStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
        .dstMask = AccessFlags(AccessFlagBit::TransferWriteBit),
        .oldLayout = options.oldLayout,
        .newLayout = TextureLayout::TransferDstOptimal,
        .texture = options.destinationTexture,
        .range = range
    };
    commandRecorder.textureMemoryBarrier(toTransferDstOptimal);

    // Now we perform the staging buffer to texture copy operation
    // clang-format off
    const BufferToTextureCopy copyCmd = {
        .srcBuffer = stagingBuffer,
        .dstTexture = options.destinationTexture,
        .dstTextureLayout = TextureLayout::TransferDstOptimal,
        .regions = options.regions
    };
    // clang-format on
    commandRecorder.copyBufferToTexture(copyCmd);

    // Finally, we transition the texture to the specified final layout
    const TextureMemoryBarrierOptions toFinalLayout = {
        .srcStages = PipelineStageFlags(PipelineStageFlagBit::TransferBit),
        .srcMask = AccessFlags(AccessFlagBit::TransferWriteBit),
        .dstStages = options.dstStages,
        .dstMask = options.dstMask,
        .oldLayout = TextureLayout::TransferDstOptimal,
        .newLayout = options.newLayout,
        .texture = options.destinationTexture,
        .range = range
    };
    commandRecorder.textureMemoryBarrier(toFinalLayout);

    auto commandBuffer = commandRecorder.finish();
    auto commandBufferHandle = commandBuffer.handle();

    // We will use a fence to know when it is safe to destroy the staging buffer
    Fence fence(m_api, m_device, FenceOptions{ .createSignalled = false });
    auto fenceHandle = fence.handle();
    UploadStagingBuffer uploadStagingBuffer{
        .fence = std::move(fence),
        .buffer = std::move(stagingBuffer),
        .commandBuffer = std::move(commandBuffer)
    };

    submit({ .commandBuffers = { commandBufferHandle }, .signalFence = fenceHandle });

    return uploadStagingBuffer;
}

} // namespace KDGpu
