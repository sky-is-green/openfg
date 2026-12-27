/* SPDX-License-Identifier: MIT */

// Real and generated frames per second, over the game.

#pragma once

#include "config/config.hpp"
#include "config/theme.hpp"
#include "layer.hpp"

#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace openfg_layer {

/// The pixels of `text` on black, `scale` pixels to a font pixel: 1 is ink.
/// `\n` starts a new line. `font` is "pixel" (5x7) or "compact" (3x5).
struct OverlayText {
    uint32_t width{};
    uint32_t height{};
    std::vector<uint8_t> ink;
};
OverlayText drawOverlayText(const std::string& text, uint32_t scale,
    const std::string& font = "pixel");

/// Live values the overlay formats into its selected lines.
struct OverlayInfo {
    bool enabled{false};
    bool paused{false};
    bool generating{false};
    bool performanceMode{false};
    bool videoSafe{false};
    bool crossGpu{false};
    bool vrrCapable{false};
    bool vrrEnabled{false};
    unsigned multiplier{2};
    int fillFps{0};
    unsigned targetFps{0};
    int maxPresentedFps{0};
    double overheadMs{0.0};
    std::string generator{"ffx"};
    std::string pacing{"adaptive"};
};

/// Rolling frame-time metrics shown by the telemetry overlay items.
struct OverlayTelemetry {
    uint64_t samples{};
    double p50Ms{};
    double p95Ms{};
    double p99Ms{};
    double low1Fps{};
    double low01Fps{};
    double jitterMs{};
};

/// Telemetry-colored RGBA8 overlay pixels (row-major, top-left origin).
struct OverlayImage {
    uint32_t width{};
    uint32_t height{};
    std::vector<uint8_t> rgba;
};

/// Compute p50/p95/p99, 1%/0.1% lows and jitter from real frame intervals in
/// milliseconds, using the same definitions as benchmark mode.
OverlayTelemetry computeOverlayTelemetry(
    const std::vector<double>& frameIntervalsMs);

/// Format the selected items into overlay text. `graph` items add no text.
/// In single-line mode text items are joined with " | ".
std::string formatOverlayText(const OverlayInfo& info,
    const openfg::config::OverlayOptions& options, uint32_t real,
    uint32_t generated, const OverlayTelemetry& telemetry);

/// Render the full overlay panel into RGBA pixels with the selected palette,
/// optional single-line layout and optional frametime graph (last entries of
/// `frameHistory` are the newest).
OverlayImage renderOverlayFrame(const OverlayInfo& info,
    const openfg::config::OverlayOptions& options, uint32_t real,
    uint32_t generated, const OverlayTelemetry& telemetry,
    const openfg::config::OverlayTheme& theme,
    const std::vector<double>& frameHistory = {}, uint32_t scale = 0);

/// Overlay rendering uses a graphics render pass; return false for a
/// present-only queue family so the layer falls back to no overlay.
bool queueFamilySupportsOverlay(VkQueueFlags flags);

class Overlay {
public:
    /// Counts one present (real frame) and the frames generated before it.
    /// Updates and draws the text while enabled; call with none of the
    /// overlay's commands still running. Rates update once a second.
    void frame(const LayerDeviceFns& fns, uint32_t generated,
               VkFormat format, VkExtent2D extent,
               const std::vector<VkImage>& images,
               const OverlayInfo& info,
               const openfg::config::OverlayOptions& options);

    [[nodiscard]] bool visible() const {
        return m_enabled && m_graphicsReady &&
            m_image.width > 0 && m_image.height > 0;
    }

    /// Draw the overlay into `image` (currently COLOR_ATTACHMENT_OPTIMAL).
    /// Returns false if the image has no framebuffer.
    bool record(const LayerDeviceFns& fns, VkCommandBuffer cmd,
        VkImage image) const;

    void destroy(const LayerDeviceFns& fns);

private:
    bool createBuffer(const LayerDeviceFns& fns, VkDeviceSize size);
    bool createGraphics(const LayerDeviceFns& fns, VkFormat format,
        VkExtent2D extent, const std::vector<VkImage>& images);
    bool rebuildFramebuffers(const LayerDeviceFns& fns);
    void updateDescriptor(const LayerDeviceFns& fns);
    void destroyBuffer(const LayerDeviceFns& fns);
    void destroyGraphics(const LayerDeviceFns& fns);

    VkBuffer m_buffer{};
    VkDeviceMemory m_memory{};
    VkDeviceSize m_size{};
    void* m_pixels{};
    VkBufferView m_bufferView{};
    OverlayImage m_image;

    // Vulkan graphics resources for alpha-blended drawing into the swapchain.
    bool m_graphicsReady{};
    VkFormat m_graphicsFormat{VK_FORMAT_UNDEFINED};
    VkExtent2D m_graphicsExtent{};
    std::vector<VkImage> m_graphicsImages;
    VkRenderPass m_renderPass{};
    VkDescriptorSetLayout m_setLayout{};
    VkPipelineLayout m_pipelineLayout{};
    VkPipeline m_pipeline{};
    VkDescriptorPool m_descriptorPool{};
    VkDescriptorSet m_descriptorSet{};
    std::vector<VkImageView> m_imageViews;
    std::vector<VkFramebuffer> m_framebuffers;

    PFN_vkCmdBeginRenderPass m_cmdBeginRenderPass{};
    PFN_vkCmdEndRenderPass m_cmdEndRenderPass{};
    PFN_vkCmdBindPipeline m_cmdBindPipeline{};
    PFN_vkCmdBindDescriptorSets m_cmdBindDescriptorSets{};
    PFN_vkCmdPushConstants m_cmdPushConstants{};
    PFN_vkCmdSetViewport m_cmdSetViewport{};
    PFN_vkCmdSetScissor m_cmdSetScissor{};
    PFN_vkCmdDraw m_cmdDraw{};

    // Rectangle and opacity for the current frame.
    float m_rect[4]{};
    float m_opacity{1.0f};

    bool m_enabled{false};
    bool m_dirty{true};
    bool m_haveState{false};
    bool m_haveOptions{false};
    OverlayInfo m_lastInfo;
    openfg::config::OverlayOptions m_lastOptions;
    VkExtent2D m_lastExtent{};

    openfg::config::OverlayTheme m_theme;
    std::string m_themeId;
    bool m_themeLoaded{false};

    std::chrono::steady_clock::time_point m_rateSince{};
    uint64_t m_windowReal{0};
    uint64_t m_windowGenerated{0};
    uint32_t m_lastReal{0};
    uint32_t m_lastGenerated{0};

    std::chrono::steady_clock::time_point m_lastFrameSample{};
    std::deque<double> m_frameHistory;
    OverlayTelemetry m_telemetry;
};

} // namespace openfg_layer
