/* SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>

#include <string>

namespace openfg_layer {

/// Resolve the opt-in `present_mode = "mailbox"` experiment. With the keep
/// policy (or when the surface does not offer MAILBOX) the application's mode
/// is returned unchanged. Otherwise the three core throttling/tearing modes
/// are rewritten to MAILBOX.
inline VkPresentModeKHR resolvePresentMode(
    VkPresentModeKHR requested,
    const std::string& policy,
    bool mailboxSupported
) {
    if (policy != "mailbox" || !mailboxSupported)
        return requested;
    if (requested == VK_PRESENT_MODE_FIFO_KHR ||
        requested == VK_PRESENT_MODE_FIFO_RELAXED_KHR ||
        requested == VK_PRESENT_MODE_IMMEDIATE_KHR)
        return VK_PRESENT_MODE_MAILBOX_KHR;
    return requested;
}

} // namespace openfg_layer
