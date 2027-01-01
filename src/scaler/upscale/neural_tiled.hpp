/* SPDX-License-Identifier: MIT */
#pragma once

#include "scaler/vulkan.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace openfg::scaler {

/// Selective Vulkan neural renderer for the EASU + neural hybrid.
///
/// The full-frame prepare and PixelShuffle passes run as usual, while each
/// convolution dispatch skips workgroups outside the selected 128x128 low-res
/// tiles expanded by the remaining receptive-field halo. Inactive plane
/// regions may be stale; the caller only composites the selected tile
/// rectangles.
class NeuralTileRenderer {
public:
    NeuralTileRenderer(
        Runtime& runtime,
        const std::string& modelPath,
        uint32_t frameRingSize = 1
    );
    ~NeuralTileRenderer();

    NeuralTileRenderer(const NeuralTileRenderer&) = delete;
    NeuralTileRenderer& operator=(const NeuralTileRenderer&) = delete;

    void resize(
        vk::Extent2D input,
        vk::Extent2D output,
        uint32_t tileSize
    );
    bool record(
        vk::CommandBuffer command,
        vk::ImageView input,
        vk::Extent2D inputExtent,
        const std::vector<uint32_t>& selectedTiles,
        vk::ImageView baseline,
        bool swapRedBlue,
        std::string& error,
        uint32_t slotIndex = 0
    );

    vk::ImageView view() const;
    vk::Extent2D outputExtent() const;
    uint32_t scale() const;
    bool valid() const;
    uint32_t tileCount() const;
    uint32_t currentSlot() const;
    uint32_t frameRingSize() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace openfg::scaler
