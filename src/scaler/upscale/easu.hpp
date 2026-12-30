/* SPDX-License-Identifier: MIT */
#pragma once

#include "scaler/scaler.hpp"
#include "scaler/vulkan.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace openfg::scaler {

/// FidelityFX Super Resolution 1.0 EASU, with optional RCAS sharpening.
class EasuUpscaler final : public Upscaler {
public:
    EasuUpscaler(
        Runtime& runtime,
        vk::Extent2D input,
        vk::Extent2D output,
        bool sharpening,
        float sharpness,
        uint32_t frameRingSize = 1
    );
    ~EasuUpscaler() override;

    void resize(vk::Extent2D input, vk::Extent2D output) override;
    void record(
        vk::CommandBuffer command,
        vk::ImageView input,
        vk::Extent2D inputExtent
    ) override;
    /// Record into a specific frame-ring slot. The slot must be free of
    /// in-flight GPU work (or protected by the caller's queue ordering).
    void recordSlot(
        vk::CommandBuffer command,
        vk::ImageView input,
        vk::Extent2D inputExtent,
        uint32_t slot
    );
    vk::ImageView view() const override;
    vk::Image image() const override;
    vk::Extent2D outputExtent() const override { return outputExtent_; }

    uint32_t frameRingSize() const { return frameRingSize_; }
    uint32_t currentSlot() const { return currentSlot_; }
    uint32_t nextSlot() const { return nextSlot_; }

private:
    struct PushConstants {
        std::array<uint32_t, 4> c0{};
        std::array<uint32_t, 4> c1{};
        std::array<uint32_t, 4> c2{};
        std::array<uint32_t, 4> c3{};
        std::array<uint32_t, 4> sample{};
    };

    struct Slot {
        vk::UniqueImage outputImage;
        vk::UniqueDeviceMemory outputMemory;
        vk::UniqueImageView outputView;
        vk::UniqueDescriptorPool easuPool;
        vk::DescriptorSet easuSet;
        vk::UniqueDescriptorPool rcasPool;
        vk::DescriptorSet rcasSet;
        bool initialized{false};
    };

    void createImages();
    void destroyImages();
    void updateEasuSet(uint32_t slot, vk::ImageView input);

    Runtime& runtime_;
    vk::Extent2D inputExtent_{};
    vk::Extent2D outputExtent_{};
    bool sharpening_{false};
    float sharpness_{0.0F};
    uint32_t frameRingSize_{1};
    uint32_t nextSlot_{};
    uint32_t currentSlot_{};

    vk::UniqueImage intermediateImage_;
    vk::UniqueDeviceMemory intermediateMemory_;
    vk::UniqueImageView intermediateView_;
    bool intermediateInitialized_{false};
    std::vector<Slot> slots_;

    vk::UniqueSampler sampler_;
    vk::UniqueDescriptorSetLayout setLayout_;
    vk::UniquePipelineLayout pipelineLayout_;
    vk::UniquePipeline easuPipeline_;
    vk::UniquePipeline rcasPipeline_;
};

} // namespace openfg::scaler
