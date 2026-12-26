/* SPDX-License-Identifier: MIT */

#include "overlay.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace openfg_layer {

namespace {

    constexpr uint32_t kGlyphWidth = 5;
    constexpr uint32_t kGlyphHeight = 7;
    constexpr uint32_t kPadding = 2;

    struct Glyph {
        char character;
        std::array<uint8_t, kGlyphHeight> rows;
    };

    // Only what the overlay says.
    constexpr Glyph kGlyphs[] = {
        {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
        {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
        {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
        {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
        {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
        {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
        {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
        {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
        {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
        {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
        {'+', {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}},
        {'=', {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}},
        {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
        {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
        {'a', {0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F}},
        {'b', {0x10, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x1E}},
        {'c', {0x00, 0x00, 0x0E, 0x10, 0x10, 0x10, 0x0E}},
        {'d', {0x01, 0x01, 0x0D, 0x13, 0x11, 0x13, 0x0D}},
        {'e', {0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E}},
        {'f', {0x06, 0x09, 0x08, 0x1C, 0x08, 0x08, 0x08}},
        {'g', {0x00, 0x00, 0x0F, 0x11, 0x0F, 0x01, 0x0E}},
        {'h', {0x10, 0x10, 0x16, 0x19, 0x11, 0x11, 0x11}},
        {'i', {0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E}},
        {'j', {0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C}},
        {'k', {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12}},
        {'l', {0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
        {'m', {0x00, 0x00, 0x1A, 0x15, 0x15, 0x15, 0x15}},
        {'n', {0x00, 0x00, 0x16, 0x19, 0x11, 0x11, 0x11}},
        {'o', {0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E}},
        {'p', {0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10}},
        {'q', {0x00, 0x00, 0x0F, 0x11, 0x0F, 0x01, 0x01}},
        {'r', {0x00, 0x00, 0x16, 0x19, 0x10, 0x10, 0x10}},
        {'s', {0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E}},
        {'t', {0x08, 0x08, 0x1C, 0x08, 0x08, 0x09, 0x06}},
        {'u', {0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D}},
        {'v', {0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04}},
        {'w', {0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A}},
        {'x', {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11}},
        {'y', {0x00, 0x00, 0x11, 0x11, 0x0F, 0x01, 0x0E}},
        {'z', {0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F}},
        {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06}},
        {':', {0x00, 0x06, 0x06, 0x00, 0x06, 0x06, 0x00}},
        {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
        {'/', {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}},
    };

    /// Opaque black or white as one texel of `format`. Empty when unknown.
    std::vector<uint8_t> texel(VkFormat format, bool white) {
        std::vector<uint8_t> bytes;
        const auto put = [&bytes](auto value) {
            bytes.resize(sizeof(value));
            std::memcpy(bytes.data(), &value, sizeof(value));
        };
        switch (format) {
            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_R8G8B8A8_SRGB:
            case VK_FORMAT_B8G8R8A8_UNORM:
            case VK_FORMAT_B8G8R8A8_SRGB:
                put(white ? uint32_t{0xFFFFFFFF} : uint32_t{0xFF000000});
                break;
            case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
                put(white ? uint32_t{0xFFFFFFFF} : uint32_t{0xC0000000});
                break;
            case VK_FORMAT_R16G16B16A16_SFLOAT:
                // Half-float 1.0 is 0x3C00.
                put(white ? uint64_t{0x3C003C003C003C00} : uint64_t{0x3C00000000000000});
                break;
            default:
                break;
        }
        return bytes;
    }

} // namespace

OverlayText drawOverlayText(const std::string& text, uint32_t scale) {
    scale = std::max(1u, scale);
    std::vector<std::string_view> lines;
    std::string_view view{text};
    size_t start = 0;
    while (true) {
        const size_t newline = view.find('\n', start);
        lines.push_back(view.substr(start,
            newline == std::string_view::npos ? std::string_view::npos
                                              : newline - start));
        if (newline == std::string_view::npos)
            break;
        start = newline + 1;
    }
    size_t columns = 0;
    for (const auto line : lines)
        columns = std::max(columns, line.size());
    if (columns == 0)
        columns = 1;

    OverlayText out;
    out.width = static_cast<uint32_t>(
        ((columns * (kGlyphWidth + 1) - 1 + 2 * kPadding)) * scale);
    out.height = static_cast<uint32_t>(
        ((lines.size() * kGlyphHeight + (lines.size() - 1) +
          2 * kPadding)) * scale);
    out.ink.assign(static_cast<size_t>(out.width) * out.height, 0);

    const uint32_t advance = (kGlyphWidth + 1) * scale;
    const uint32_t lineStep = (kGlyphHeight + 1) * scale;
    const uint32_t leftPad = kPadding * scale;
    const uint32_t topPad = kPadding * scale;

    for (size_t lineIndex = 0; lineIndex < lines.size(); lineIndex++) {
        const auto line = lines[lineIndex];
        for (size_t i = 0; i < line.size(); i++) {
            const auto glyph = std::find_if(std::begin(kGlyphs), std::end(kGlyphs),
                [&](const Glyph& g) { return g.character == line[i]; });
            if (glyph == std::end(kGlyphs))
                continue;
            for (uint32_t y = 0; y < kGlyphHeight * scale; y++) {
                for (uint32_t x = 0; x < kGlyphWidth * scale; x++) {
                    if (!((glyph->rows[y / scale] >> (kGlyphWidth - 1 - x / scale)) & 1))
                        continue;
                    const uint32_t column = leftPad +
                        static_cast<uint32_t>(i) * advance + x;
                    const uint32_t row = topPad +
                        static_cast<uint32_t>(lineIndex) * lineStep + y;
                    if (column < out.width && row < out.height)
                        out.ink[static_cast<size_t>(row) * out.width + column] = 1;
                }
            }
        }
    }
    return out;
}

void Overlay::frame(
    const LayerDeviceFns& fns,
    uint32_t generated,
    VkFormat format,
    VkExtent2D extent,
    bool enabled,
    bool paused,
    unsigned multiplier,
    unsigned fillFps,
    const std::string& generator,
    bool generating
) {
    const auto now = std::chrono::steady_clock::now();
    if (m_rateSince == std::chrono::steady_clock::time_point{}) {
        m_rateSince = now;
        m_windowReal = 0;
        m_windowGenerated = 0;
    }
    m_windowReal++;
    m_windowGenerated += generated;
    const double elapsed =
        std::chrono::duration<double>(now - m_rateSince).count();
    if (elapsed >= 1.0) {
        m_lastReal = static_cast<uint32_t>(std::lround(
            static_cast<double>(m_windowReal) / elapsed));
        m_lastGenerated = static_cast<uint32_t>(std::lround(
            static_cast<double>(m_windowGenerated) / elapsed));
        m_windowReal = 0;
        m_windowGenerated = 0;
        m_rateSince = now;
        m_dirty = true;
    }

    if (m_enabled != enabled) {
        m_enabled = enabled;
        m_dirty = true;
    }
    if (!m_haveState || m_lastPaused != paused ||
        m_lastGenerating != generating ||
        m_lastMultiplier != multiplier || m_lastFillFps != fillFps ||
        m_lastGenerator != generator || m_lastExtent.width != extent.width ||
        m_lastExtent.height != extent.height) {
        m_haveState = true;
        m_lastPaused = paused;
        m_lastGenerating = generating;
        m_lastMultiplier = multiplier;
        m_lastFillFps = fillFps;
        m_lastGenerator = generator;
        m_lastExtent = extent;
        m_dirty = true;
    }
    if (!m_enabled || !m_dirty)
        return;

    const std::string line1 = "OpenFG  " + std::to_string(m_lastReal) +
        " real + " + std::to_string(m_lastGenerated) + " gen = " +
        std::to_string(m_lastReal + m_lastGenerated);
    std::string line2 = std::to_string(multiplier) + "x " + generator;
    if (fillFps > 0)
        line2 += "  fill " + std::to_string(fillFps);
    line2 += "  ";
    line2 += paused ? "paused" : (generating ? "running" : "idle");

    const uint32_t scale = std::max(2u, extent.height / 360u);
    auto text = drawOverlayText(line1 + "\n" + line2, scale);
    m_margin = kGlyphHeight * scale;
    const auto black = texel(format, false);
    const auto white = texel(format, true);
    const size_t size = text.ink.size() * black.size();
    if (size > 0 && text.width + m_margin <= extent.width &&
        text.height + m_margin <= extent.height && create(fns, size)) {
        std::vector<uint8_t> pixels(size);
        for (size_t i = 0; i < text.ink.size(); i++) {
            const auto& from = text.ink[i] ? white : black;
            std::memcpy(pixels.data() + i * from.size(), from.data(), from.size());
        }
        std::memcpy(m_pixels, pixels.data(), size);
        m_text = std::move(text);
        m_extent = extent;
        m_dirty = false;
    }
}

bool Overlay::create(const LayerDeviceFns& fns, VkDeviceSize size) {
    if (m_size >= size)
        return true;
    // A previously submitted command may still be reading the old buffer
    // (especially on the overlay-only path, which has no generation fence).
    if (m_buffer && fns.deviceWaitIdle)
        fns.deviceWaitIdle(fns.device);
    destroy(fns);
    const auto get = [&fns](const char* name) { return fns.gdpa(fns.device, name); };
    const auto createBuffer = reinterpret_cast<PFN_vkCreateBuffer>(get("vkCreateBuffer"));
    const auto requirementsOf = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
        get("vkGetBufferMemoryRequirements"));
    const auto bind = reinterpret_cast<PFN_vkBindBufferMemory>(get("vkBindBufferMemory"));
    const auto map = reinterpret_cast<PFN_vkMapMemory>(get("vkMapMemory"));
    m_copy = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(get("vkCmdCopyBufferToImage"));
    if (!createBuffer || !requirementsOf || !bind || !map || !m_copy)
        return false;

    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (createBuffer(fns.device, &info, nullptr, &m_buffer) != VK_SUCCESS)
        return false;
    VkMemoryRequirements requirements{};
    requirementsOf(fns.device, m_buffer, &requirements);

    VkPhysicalDeviceMemoryProperties memory{};
    fns.getPhysDevMemoryProperties(fns.physdev, &memory);
    constexpr VkMemoryPropertyFlags wantedFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = UINT32_MAX;
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags & wantedFlags) == wantedFlags) {
            allocate.memoryTypeIndex = i;
            break;
        }
    }
    if (allocate.memoryTypeIndex == UINT32_MAX ||
        fns.allocateMemory(fns.device, &allocate, nullptr, &m_memory) != VK_SUCCESS ||
        bind(fns.device, m_buffer, m_memory, 0) != VK_SUCCESS ||
        map(fns.device, m_memory, 0, VK_WHOLE_SIZE, 0, &m_pixels) != VK_SUCCESS) {
        destroy(fns);
        return false;
    }
    m_size = size;
    return true;
}

void Overlay::record(VkCommandBuffer cmd, VkImage image) const {
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    // Bottom left, where it does not cover the middle of the scene.
    region.imageOffset = {static_cast<int32_t>(m_margin),
        static_cast<int32_t>(m_extent.height - m_margin - m_text.height), 0};
    region.imageExtent = {m_text.width, m_text.height, 1};
    m_copy(cmd, m_buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
}

void Overlay::destroy(const LayerDeviceFns& fns) {
    if (m_buffer) {
        reinterpret_cast<PFN_vkDestroyBuffer>(
            fns.gdpa(fns.device, "vkDestroyBuffer"))(fns.device, m_buffer, nullptr);
    }
    // Also unmaps it.
    if (m_memory)
        fns.freeMemory(fns.device, m_memory, nullptr);
    m_buffer = {};
    m_memory = {};
    m_size = 0;
    m_pixels = nullptr;
    m_text = {};
    m_extent = {};
    // Keep the rate counters across a swapchain-state reset, but force the
    // text to be rebuilt with fresh resources on the next frame.
    m_dirty = true;
}

} // namespace openfg_layer
