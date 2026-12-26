/* SPDX-License-Identifier: MIT */

// Real and generated frames per second, over the game.

#pragma once

#include "layer.hpp"

#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace openfg_layer {

/// The pixels of `text` on black, `scale` pixels to a font pixel: 1 is ink.
/// `\n` starts a new line.
struct OverlayText {
    uint32_t width{};
    uint32_t height{};
    std::vector<uint8_t> ink;
};
OverlayText drawOverlayText(const std::string& text, uint32_t scale);

class Overlay {
public:
    /// Counts one present (real frame) and the frames generated before it.
    /// Draws the text while enabled; call with none of the overlay's commands
    /// still running. Rates update once a second.
    void frame(const LayerDeviceFns& fns, uint32_t generated,
               VkFormat format, VkExtent2D extent, bool enabled,
               bool paused, unsigned multiplier, unsigned fillFps,
               const std::string& generator, bool generating);

    [[nodiscard]] bool visible() const {
        return m_enabled && m_text.width > 0 && !m_text.ink.empty();
    }

    /// `image` is in TRANSFER_DST_OPTIMAL.
    void record(VkCommandBuffer cmd, VkImage image) const;

    void destroy(const LayerDeviceFns& fns);

private:
    bool create(const LayerDeviceFns& fns, VkDeviceSize size);

    VkBuffer m_buffer{};
    VkDeviceMemory m_memory{};
    VkDeviceSize m_size{};
    void* m_pixels{};
    PFN_vkCmdCopyBufferToImage m_copy{};
    OverlayText m_text;
    VkExtent2D m_extent{};
    uint32_t m_margin{};

    bool m_enabled{false};
    bool m_dirty{true};
    bool m_haveState{false};
    bool m_lastPaused{false};
    bool m_lastGenerating{false};
    unsigned m_lastMultiplier{};
    unsigned m_lastFillFps{};
    std::string m_lastGenerator;
    VkExtent2D m_lastExtent{};

    std::chrono::steady_clock::time_point m_rateSince{};
    uint64_t m_windowReal{0};
    uint64_t m_windowGenerated{0};
    uint32_t m_lastReal{0};
    uint32_t m_lastGenerated{0};
};

} // namespace openfg_layer
