/* SPDX-License-Identifier: MIT */

#include "scaler/capture/raw_file.hpp"

#include "vkutil/vkutil.hpp"

#include <chrono>
#include <stdexcept>

namespace openfg::scaler {

RawFrameSource::RawFrameSource(
    Runtime& runtime,
    vk::Extent2D extent,
    std::string path,
    std::string timestampsPath
)
    : runtime_{runtime},
      extent_{extent},
      path_{std::move(path)},
      timestampsPath_{std::move(timestampsPath)}
{
    if (extent.width == 0 || extent.height == 0)
        throw std::runtime_error("raw frame source extent must be non-zero");
    createResources();
}

RawFrameSource::~RawFrameSource()
{
    stop();
}

void RawFrameSource::createResources()
{
    image_ = vkutil::createImage(
        runtime_.dld, *runtime_.device, extent_,
        vk::Format::eR8G8B8A8Unorm, 1,
        vk::ImageUsageFlagBits::eSampled |
        vk::ImageUsageFlagBits::eTransferDst);
    const auto requirements =
        runtime_.device->getImageMemoryRequirements(*image_, runtime_.dld);
    memory_ = vkutil::allocateMemory(
        runtime_.dld, *runtime_.device, runtime_.physical,
        requirements.size, requirements.memoryTypeBits);
    runtime_.device->bindImageMemory(
        *image_, *memory_, 0, runtime_.dld);
    view_ = vkutil::createImageView(
        runtime_.dld, *runtime_.device, *image_,
        vk::Format::eR8G8B8A8Unorm, 1);

    stagingSize_ = static_cast<vk::DeviceSize>(extent_.width) *
        extent_.height * 4;
    auto [buffer, memory] = vkutil::createBuffer(
        runtime_.dld, *runtime_.device, runtime_.physical,
        vk::BufferUsageFlagBits::eTransferSrc, nullptr,
        static_cast<size_t>(stagingSize_));
    staging_ = std::move(buffer);
    stagingMemory_ = std::move(memory);
    if (runtime_.device->mapMemory(
            *stagingMemory_, 0, stagingSize_, {}, &mapped_, runtime_.dld) !=
        vk::Result::eSuccess)
        throw std::runtime_error("cannot map raw frame staging buffer");

    commandPool_ = vkutil::createCommandPool(
        runtime_.dld, *runtime_.device, runtime_.queueFamily);
    command_ = vkutil::createCommandBuffer(
        runtime_.dld, *runtime_.device, *commandPool_);
    fence_ = vkutil::createFence(runtime_.dld, *runtime_.device);
}

bool RawFrameSource::upload(std::string& error)
{
    command_->reset({}, runtime_.dld);
    command_->begin(
        { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
        runtime_.dld);

    const vk::ImageMemoryBarrier toTransfer{
        .srcAccessMask = initialized_
            ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
            : vk::AccessFlags{},
        .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
        .oldLayout = initialized_
            ? vk::ImageLayout::eShaderReadOnlyOptimal
            : vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eTransferDstOptimal,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = *image_,
        .subresourceRange = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .levelCount = 1,
            .layerCount = 1
        }
    };
    command_->pipelineBarrier(
        initialized_ ? vk::PipelineStageFlagBits::eFragmentShader
                     : vk::PipelineStageFlagBits::eTopOfPipe,
        vk::PipelineStageFlagBits::eTransfer, {}, {}, {},
        { toTransfer }, runtime_.dld);

    const vk::BufferImageCopy region{
        .imageSubresource = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1
        },
        .imageExtent = { extent_.width, extent_.height, 1 }
    };
    command_->copyBufferToImage(*staging_,
        *image_, vk::ImageLayout::eTransferDstOptimal, { region },
        runtime_.dld);

    const vk::ImageMemoryBarrier toSample{
        .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
        .dstAccessMask = vk::AccessFlagBits::eShaderRead,
        .oldLayout = vk::ImageLayout::eTransferDstOptimal,
        .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
        .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
        .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
        .image = *image_,
        .subresourceRange = {
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .levelCount = 1,
            .layerCount = 1
        }
    };
    command_->pipelineBarrier(
        vk::PipelineStageFlagBits::eTransfer,
        vk::PipelineStageFlagBits::eFragmentShader, {}, {}, {},
        { toSample }, runtime_.dld);
    command_->end(runtime_.dld);

    runtime_.device->resetFences(*fence_, runtime_.dld);
    runtime_.queue.submit({{
        .commandBufferCount = 1,
        .pCommandBuffers = &*command_
    }}, *fence_, runtime_.dld);
    if (runtime_.device->waitForFences(
            *fence_, true, UINT64_MAX, runtime_.dld) !=
        vk::Result::eSuccess) {
        error = "raw frame upload fence wait failed";
        return false;
    }
    initialized_ = true;
    return true;
}

bool RawFrameSource::start(std::string& error)
{
    if (started_)
        return true;
    input_.open(path_, std::ios::binary);
    if (!input_) {
        error = "cannot open raw frame stream " + path_;
        return false;
    }
    if (!timestampsPath_.empty()) {
        timestamps_.open(timestampsPath_);
        if (!timestamps_) {
            error = "cannot open timestamp stream " + timestampsPath_;
            return false;
        }
    }
    started_ = true;
    return true;
}

bool RawFrameSource::next(Frame& frame, std::string& error)
{
    if (!started_) {
        error = "raw frame source was not started";
        return false;
    }
    input_.read(static_cast<char*>(mapped_),
        static_cast<std::streamsize>(stagingSize_));
    if (input_.gcount() != static_cast<std::streamsize>(stagingSize_)) {
        error = "end of raw frame stream";
        return false;
    }
    if (!upload(error))
        return false;
    frame.image = *image_;
    frame.view = *view_;
    frame.extent = extent_;
    frame.format = vk::Format::eR8G8B8A8Unorm;
    frame.sequence = ++sequence_;
    uint64_t timestampNs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    if (timestamps_.is_open()) {
        std::string line;
        if (std::getline(timestamps_, line)) {
            try {
                timestampNs = std::stoull(line);
            } catch (const std::exception&) {
            }
        }
    }
    frame.timestampNs = timestampNs;
    return true;
}

void RawFrameSource::stop()
{
    started_ = false;
    if (input_.is_open())
        input_.close();
}

std::string RawFrameSource::description() const
{
    return "raw RGBA file " + path_ + " " +
        std::to_string(extent_.width) + "x" +
        std::to_string(extent_.height);
}

} // namespace openfg::scaler
