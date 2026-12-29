/* SPDX-License-Identifier: MIT */
#pragma once

#include "scaler/scaler.hpp"
#include "scaler/vulkan.hpp"

#include <cstdint>
#include <fstream>
#include <string>

namespace openfg::scaler {

/// Reads raw tightly-packed RGBA8 frames from a file or FIFO. This is a local
/// benchmark/replay source; it is not used for normal game capture.
class RawFrameSource final : public CaptureSource {
public:
    RawFrameSource(
        Runtime& runtime,
        vk::Extent2D extent,
        std::string path,
        std::string timestampsPath = {}
    );
    ~RawFrameSource() override;

    bool start(std::string& error) override;
    bool next(Frame& frame, std::string& error) override;
    void stop() override;
    std::string description() const override;

private:
    void createResources();
    bool upload(std::string& error);

    Runtime& runtime_;
    vk::Extent2D extent_;
    std::string path_;
    std::string timestampsPath_;
    std::ifstream input_;
    std::ifstream timestamps_;
    bool started_{};
    bool initialized_{};
    uint64_t sequence_{};

    vk::UniqueImage image_;
    vk::UniqueDeviceMemory memory_;
    vk::UniqueImageView view_;
    vk::UniqueBuffer staging_;
    vk::UniqueDeviceMemory stagingMemory_;
    void* mapped_{};
    vk::DeviceSize stagingSize_{};
    vk::UniqueCommandPool commandPool_;
    vk::UniqueCommandBuffer command_;
    vk::UniqueFence fence_;
};

} // namespace openfg::scaler
