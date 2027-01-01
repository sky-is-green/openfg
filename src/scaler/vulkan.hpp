/* SPDX-License-Identifier: MIT */
#pragma once

#include <vk>

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>

namespace openfg::scaler {

/// A device handle that either owns its VkDevice or borrows one from an
/// external compositor. Existing code uses `*runtime.device` and
/// `runtime.device->...`, so the wrapper preserves both forms.
class DeviceHandle {
public:
    DeviceHandle() = default;

    DeviceHandle(vk::UniqueDevice owned)
        : owned_{std::move(owned)} {}

    DeviceHandle(vk::Device borrowed)
        : borrowed_{borrowed}, borrowedSet_{true} {}

    DeviceHandle& operator=(vk::UniqueDevice owned) {
        owned_ = std::move(owned);
        borrowed_ = vk::Device{};
        borrowedSet_ = false;
        return *this;
    }

    DeviceHandle& operator=(vk::Device borrowed) {
        owned_ = vk::UniqueDevice{};
        borrowed_ = borrowed;
        borrowedSet_ = true;
        return *this;
    }

    const vk::Device& operator*() const {
        return borrowedSet_ ? borrowed_ : *owned_;
    }

    const vk::Device* operator->() const {
        return &**this;
    }

    explicit operator bool() const {
        return borrowedSet_ || static_cast<bool>(owned_);
    }

    bool owned() const {
        return !borrowedSet_ && static_cast<bool>(owned_);
    }

private:
    vk::UniqueDevice owned_;
    vk::Device borrowed_{};
    bool borrowedSet_{false};
};

/// Vulkan objects shared by the capture source, upscaler and presenter.
/// The instance and surface are owned by the caller unless created by
/// createRuntime(). createBorrowedRuntime() borrows an external compositor's
/// physical device, logical device and queue, and keeps every image in
/// VK_IMAGE_LAYOUT_GENERAL so it can share command buffers with that device.
struct Runtime {
    vk::detail::DispatchLoaderDynamic dld;
    vk::UniqueInstance instance;
    vk::PhysicalDevice physical;
    DeviceHandle device;
    vk::Queue queue;
    uint32_t queueFamily{};
    vk::Queue computeQueue;
    uint32_t computeQueueFamily{};
    bool asyncCompute{};
    vk::UniqueCommandPool commandPool;
    std::string deviceName;
    float timestampPeriod{1.0F};
    bool shaderFloat16{};
    bool storage16{};
    bool timelineSemaphore{};
    vk::ImageLayout imageReadLayout{vk::ImageLayout::eShaderReadOnlyOptimal};
};

/// Device resources borrowed from a compositor. Only non-owning handles are
/// passed; the compositor keeps them alive for the lifetime of the Runtime.
struct BorrowedDevice {
    vk::Instance instance{};
    vk::PhysicalDevice physical{};
    vk::Device device{};
    vk::Queue queue{};
    uint32_t queueFamily{};
    vk::Queue computeQueue{};
    uint32_t computeQueueFamily{};
    bool asyncCompute{};
    bool shaderFloat16{};
    bool storage16{};
    bool timelineSemaphore{};
    bool generalImageLayout{true};
};

/// Create a Runtime around an existing compositor device and queue. The
/// returned Runtime does not own or destroy the Vulkan instance or device.
std::unique_ptr<Runtime> createBorrowedRuntime(const BorrowedDevice& device);

/// Create the instance and device. `surfaceFactory` is called after the
/// instance exists so the window backend can create its Vulkan surface.
/// It may be empty for headless runs.
using SurfaceFactory = std::function<bool(vk::Instance, vk::SurfaceKHR&)>;

std::unique_ptr<Runtime> createRuntime(
    const std::string& appName,
    std::span<const char* const> instanceExtensions,
    std::span<const char* const> deviceExtensions,
    const std::string& gpu,
    const SurfaceFactory& surfaceFactory = {},
    bool presentTiming = false
);

/// Read an RGBA8 image back into a tightly packed buffer. The image is
/// restored to currentLayout. waitSemaphore/waitValue optionally wait on a
/// timeline semaphore (for example a compositor acquire point) before the copy.
bool readbackRgba8(
    Runtime& runtime,
    vk::Image image,
    vk::Extent2D extent,
    vk::ImageLayout currentLayout,
    std::string& data,
    std::string& error,
    vk::Semaphore waitSemaphore = {},
    uint64_t waitValue = 0
);

} // namespace openfg::scaler
