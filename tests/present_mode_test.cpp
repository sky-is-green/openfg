/* SPDX-License-Identifier: MIT */

#include "layer/present_mode.hpp"

#include <cstdio>

namespace {

    int failures{0};

    void expect(bool condition, const char* message) {
        if (condition)
            return;
        std::fprintf(stderr, "FAIL: %s\n", message);
        failures++;
    }

}

int main() {
    using openfg_layer::resolvePresentMode;

    expect(resolvePresentMode(VK_PRESENT_MODE_FIFO_KHR, "keep", true) ==
        VK_PRESENT_MODE_FIFO_KHR, "keep policy leaves FIFO untouched");
    expect(resolvePresentMode(VK_PRESENT_MODE_IMMEDIATE_KHR, "keep", true) ==
        VK_PRESENT_MODE_IMMEDIATE_KHR, "keep policy leaves IMMEDIATE untouched");
    expect(resolvePresentMode(VK_PRESENT_MODE_FIFO_KHR, "mailbox", true) ==
        VK_PRESENT_MODE_MAILBOX_KHR, "mailbox rewrites FIFO");
    expect(resolvePresentMode(VK_PRESENT_MODE_FIFO_RELAXED_KHR, "mailbox", true) ==
        VK_PRESENT_MODE_MAILBOX_KHR, "mailbox rewrites FIFO_RELAXED");
    expect(resolvePresentMode(VK_PRESENT_MODE_IMMEDIATE_KHR, "mailbox", true) ==
        VK_PRESENT_MODE_MAILBOX_KHR, "mailbox rewrites IMMEDIATE");
    expect(resolvePresentMode(VK_PRESENT_MODE_MAILBOX_KHR, "mailbox", true) ==
        VK_PRESENT_MODE_MAILBOX_KHR, "mailbox leaves MAILBOX alone");
    expect(resolvePresentMode(VK_PRESENT_MODE_FIFO_KHR, "mailbox", false) ==
        VK_PRESENT_MODE_FIFO_KHR,
        "mailbox policy falls back when MAILBOX is unsupported");
    expect(resolvePresentMode(VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR,
        "mailbox", true) == VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR,
        "mailbox does not rewrite unrelated shared modes");

    if (failures == 0)
        std::printf("present mode checks passed\n");
    return failures == 0 ? 0 : 1;
}
