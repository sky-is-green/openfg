/* SPDX-License-Identifier: MIT */
#pragma once

#include <vk>

#include <cstdint>
#include <string>

namespace openfg::scaler {

struct Runtime;

/// One captured frame. The image is owned by the capture source and is
/// valid until the next call to CaptureSource::next().
struct Frame {
    vk::Image image{};
    vk::ImageView view{};
    vk::Extent2D extent{};
    vk::Format format{vk::Format::eUndefined};
    uint64_t sequence{};
    uint64_t timestampNs{};
    vk::Semaphore gateSemaphore{};
    uint64_t gateValue{};
    /// Optional GPU readiness dependency for the capture image. Async
    /// PipeWire DMA-BUF copies signal this timeline when the ring image is
    /// ready for the upscaler and presenter.
    vk::Semaphore readySemaphore{};
    uint64_t readyValue{};
    /// Deferred/cross-frame gate scheduling hints for compositor backends.
    /// gateComplete: the previous frame's recorded gate command has finished.
    /// recordGate: allow recording this frame's gate pass in record().
    bool gateComplete{false};
    bool recordGate{false};
};

/// Capture backends produce frames at the game/render resolution. The
/// upscaler and presenter do not know which backend is in use.
class CaptureSource {
public:
    virtual ~CaptureSource() = default;
    virtual bool start(std::string& error) = 0;

    /// Wait for the next frame. Returns false with an error on fatal failure
    /// or when the source has been stopped.
    virtual bool next(Frame& frame, std::string& error) = 0;
    virtual void stop() = 0;

    /// Human-readable description used in logs (for example
    /// "pipewire monitor 1280x720 BGRA").
    virtual std::string description() const = 0;

    /// True when the source can hold a previously returned frame while the
    /// next frame is captured (rotating capture ring), allowing the presenter
    /// fence wait to overlap the next capture.
    virtual bool supportsAsyncCapture() const { return false; }
};

/// Spatial upscaler. It consumes a sampled image in
/// VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL and leaves its output in the same
/// layout so the presenter can sample it.
class Upscaler {
public:
    virtual ~Upscaler() = default;
    virtual void resize(vk::Extent2D input, vk::Extent2D output) = 0;

    /// Optional work before the present command buffer is recorded. The
    /// default is a no-op. The ncnn validation backend reads the frame back,
    /// runs inference and uploads its output here; the Vulkan neural backend
    /// records its inference in record() instead.
    virtual bool prepare(
        Runtime&,
        const Frame&,
        std::string&
    ) { return true; }

    virtual void record(
        vk::CommandBuffer command,
        vk::ImageView input,
        vk::Extent2D inputExtent
    ) = 0;
    virtual vk::ImageView view() const = 0;
    /// Backing image for view(); empty for pass-through shims that do not own
    /// a Vulkan image.
    virtual vk::Image image() const { return {}; }
    virtual vk::Extent2D outputExtent() const = 0;
};

} // namespace openfg::scaler
