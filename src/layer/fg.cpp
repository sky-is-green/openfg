/* SPDX-License-Identifier: MIT */

// Frame generation for the openfg layer.
//
// One backend instance per device (kept across swapchain recreation) and one
// context per swapchain. The application presents normally; the layer copies
// the real frame into the backend source image, interpolates
// `multiplier - 1` frames (2x/3x/4x), and inserts them before the real
// present. Anything unexpected falls back to a normal present rather than
// breaking the application.

#include "layer.hpp"
#include "benchmark.hpp"
#include "config/config.hpp"
#include "control/control.hpp"
#include "display.hpp"
#include "openfg_backend.hpp"
#include "overlay.hpp"
#include "pacing.hpp"
#include "plugin_generator.hpp"
#include "status.hpp"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <atomic>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace openfg_layer {

struct PacedPresentExtras {
    bool havePresentId{false};
    uint64_t presentId{};
    bool havePresentMode{false};
    VkPresentModeKHR presentMode{VK_PRESENT_MODE_FIFO_KHR};
    bool havePresentFence{false};
    VkFence presentFence{VK_NULL_HANDLE};
};

/// Copy the common optional present-chain structures into a self-contained
/// job. Present regions are hints and can be dropped (full-frame damage);
/// present IDs, per-present modes and present fences must be preserved.
inline bool parsePacedPresentExtras(
    const VkPresentInfoKHR* info,
    PacedPresentExtras& extras
) {
    if (!info)
        return false;
    for (const auto* base =
             static_cast<const VkBaseInStructure*>(info->pNext);
         base; base = base->pNext) {
        switch (base->sType) {
            case VK_STRUCTURE_TYPE_PRESENT_REGIONS_KHR: {
                const auto* regions =
                    reinterpret_cast<const VkPresentRegionsKHR*>(base);
                if (regions->swapchainCount != 1)
                    return false;
                // Incremental-present damage is an optimization hint; a
                // deferred full-frame present is still valid.
                break;
            }
            case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT: {
                const auto* mode =
                    reinterpret_cast<const VkSwapchainPresentModeInfoEXT*>(base);
                if (mode->swapchainCount != 1 || !mode->pPresentModes)
                    return false;
                extras.havePresentMode = true;
                extras.presentMode = mode->pPresentModes[0];
                break;
            }
            case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT: {
                const auto* fence =
                    reinterpret_cast<const VkSwapchainPresentFenceInfoEXT*>(base);
                if (fence->swapchainCount != 1 || !fence->pFences)
                    return false;
                extras.havePresentFence = true;
                extras.presentFence = fence->pFences[0];
                break;
            }
            case VK_STRUCTURE_TYPE_PRESENT_ID_KHR: {
                const auto* id =
                    reinterpret_cast<const VkPresentIdKHR*>(base);
                if (id->swapchainCount != 1 || !id->pPresentIds)
                    return false;
                extras.havePresentId = true;
                extras.presentId = id->pPresentIds[0];
                break;
            }
            default:
                return false;
        }
    }
    return true;
}

struct PacedPresentEntry {
    VkSemaphore wait{};
    uint32_t imageIndex{};
    PacedPresentExtras extras;
};

struct PacedPresentJob {
    std::array<PacedPresentEntry, openfg::kMaxInterpolatedFrames + 1> entries{};
    uint32_t count{};
    double holdMs{};
    /// 2x keeps the generated present inline and holds before the deferred
    /// real frame. 3x/4x hand the whole sequence to the worker and hold
    /// between each pair of presents.
    bool holdBeforeFirst{false};
};

/// Experimental half-frame presentation worker. For 2x it owns only the
/// final real-frame vkQueuePresentKHR call; for 3x/4x it also presents the
/// generated frames one half-share apart. All GPU work stays on the
/// application's present call. One job is pending at a time and the next
/// present/device wait drains it before touching queue or swapchain state.
class PacedPresenter {
public:
    PacedPresenter(
        PFN_vkQueuePresentKHR nextPresent,
        VkQueue queue,
        VkSwapchainKHR swapchain
    ) : m_nextPresent(nextPresent), m_queue(queue),
        m_swapchain(swapchain), m_thread(&PacedPresenter::run, this) {}

    ~PacedPresenter() {
        stop();
    }

    PacedPresenter(const PacedPresenter&) = delete;
    PacedPresenter& operator=(const PacedPresenter&) = delete;

    void submit(const PacedPresentJob& job) {
        (void)waitIdle();
        {
            std::lock_guard lock(m_mutex);
            m_job = job;
            m_result = VK_SUCCESS;
            m_hasJob = true;
        }
        m_cv.notify_all();
    }

    VkResult waitIdle() {
        std::unique_lock lock(m_mutex);
        m_cv.wait(lock, [&] { return !m_hasJob && !m_busy; });
        const VkResult result = m_result;
        m_result = VK_SUCCESS;
        return result;
    }

    void stop() {
        {
            std::lock_guard lock(m_mutex);
            if (!m_thread.joinable())
                return;
            m_stop = true;
        }
        m_cv.notify_all();
        m_thread.join();
    }

private:
    VkResult presentEntry(const PacedPresentEntry& entry) {
        VkPresentIdKHR presentId{};
        presentId.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR;
        presentId.swapchainCount = 1;
        presentId.pPresentIds = &entry.extras.presentId;
        VkSwapchainPresentModeInfoEXT presentMode{};
        presentMode.sType =
            VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_EXT;
        presentMode.swapchainCount = 1;
        presentMode.pPresentModes = &entry.extras.presentMode;
        VkSwapchainPresentFenceInfoEXT presentFence{};
        presentFence.sType =
            VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
        presentFence.swapchainCount = 1;
        presentFence.pFences = &entry.extras.presentFence;

        VkPresentInfoKHR info{};
        info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &entry.wait;
        info.swapchainCount = 1;
        info.pSwapchains = &m_swapchain;
        info.pImageIndices = &entry.imageIndex;
        const void* tail = nullptr;
        if (entry.extras.havePresentId) {
            presentId.pNext = tail;
            tail = &presentId;
        }
        if (entry.extras.havePresentMode) {
            presentMode.pNext = tail;
            tail = &presentMode;
        }
        if (entry.extras.havePresentFence) {
            presentFence.pNext = tail;
            tail = &presentFence;
        }
        info.pNext = tail;
        OptionalQueueLock queueLock;
        return m_nextPresent(m_queue, &info);
    }

    void run() {
        std::unique_lock lock(m_mutex);
        for (;;) {
            m_cv.wait(lock, [&] { return m_stop || m_hasJob; });
            if (!m_hasJob) {
                if (m_stop)
                    break;
                continue;
            }
            const PacedPresentJob job = m_job;
            m_hasJob = false;
            m_busy = true;
            VkResult result = VK_SUCCESS;
            for (uint32_t i = 0; i < job.count; i++) {
                const bool shouldHold = job.holdMs > 0.0 &&
                    (i > 0 || job.holdBeforeFirst);
                if (shouldHold && !m_stop) {
                    const auto until = std::chrono::steady_clock::now() +
                        std::chrono::duration_cast<
                            std::chrono::steady_clock::duration>(
                            std::chrono::duration<double, std::milli>(
                                job.holdMs));
                    while (!m_stop &&
                        std::chrono::steady_clock::now() < until) {
                        m_cv.wait_until(lock, until);
                    }
                }
                const PacedPresentEntry entry = job.entries[i];
                lock.unlock();
                const VkResult entryResult = presentEntry(entry);
                lock.lock();
                if (entryResult != VK_SUCCESS &&
                    (result == VK_SUCCESS || (entryResult < 0 && result >= 0))) {
                    result = entryResult;
                }
            }
            m_result = result;
            m_busy = false;
            m_cv.notify_all();
            if (m_stop && !m_hasJob)
                break;
        }
    }

    PFN_vkQueuePresentKHR m_nextPresent{};
    VkQueue m_queue{};
    VkSwapchainKHR m_swapchain{};
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_stop{false};
    bool m_hasJob{false};
    bool m_busy{false};
    PacedPresentJob m_job;
    VkResult m_result{VK_SUCCESS};
};

} // namespace openfg_layer

namespace {

    using openfg_layer::SwapchainInfo;

    constexpr const char* TAG = "[openfg]";

    const openfg::config::LoadResult& layerConfig() {
        return openfg::config::processConfig();
    }

    const openfg::config::Config& activeConfig() {
        static const openfg::config::Config config = [] {
            const auto& loaded = layerConfig();
            return openfg::config::withVideoProfile(
                loaded.config, openfg::config::processNames());
        }();
        return config;
    }

    std::FILE* g_log{};

    std::string processLabel() {
        const auto names = openfg::config::processNames();
        for (const auto& name : names) {
            if (name.size() <= 4)
                continue;
            std::string lower = name;
            for (char& c : lower)
                c = static_cast<char>(
                    std::tolower(static_cast<unsigned char>(c)));
            if (!lower.ends_with(".exe"))
                continue;
            const size_t separator = name.find_last_of("/\\");
            return separator == std::string::npos
                ? name : name.substr(separator + 1);
        }
        return names.empty() ? "unknown" : names.front();
    }

    void logLine(const char* format, ...) {
        using namespace std::chrono;
        char stamp[32];
        const auto now = system_clock::now();
        const auto seconds = system_clock::to_time_t(now);
        const auto millis =
            duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
        std::tm local{};
        localtime_r(&seconds, &local);
        std::snprintf(stamp, sizeof(stamp), "%02d:%02d:%02d.%03d",
            local.tm_hour, local.tm_min, local.tm_sec,
            static_cast<int>(millis.count()));

        va_list args;
        va_start(args, format);
        std::fprintf(stderr, "[%s] ", stamp);
        std::vfprintf(stderr, format, args);
        va_end(args);
        if (g_log) {
            va_start(args, format);
            std::fprintf(g_log, "[%s] ", stamp);
            std::vfprintf(g_log, format, args);
            va_end(args);
            std::fflush(g_log);
        }
    }

    // Per-frame tracing is far too noisy for a game session. Keep it behind
    // an explicit environment variable so debug=true only enables the
    // periodic file log.
    bool trace() {
        static const bool value = [] {
            const char* text = std::getenv("OPENFG_TRACE");
            return text && *text && std::strcmp(text, "0") != 0;
        }();
        return value;
    }

    double pacedHoldOverrideMs() {
        static const double value = [] {
            const char* text = std::getenv("OPENFG_PACED_HOLD_MS");
            if (!text || !*text)
                return 0.0;
            char* end = nullptr;
            const double parsed = std::strtod(text, &end);
            if (end == text || *end != '\0' || !(parsed > 0.0) ||
                parsed > 100.0)
                return 0.0;
            return parsed;
        }();
        return value;
    }

    void openLog() {
        static bool tried{false};
        if (tried)
            return;
        tried = true;
        if (!activeConfig().debug)
            return;

        std::filesystem::path path;
        if (const char* overridePath = std::getenv("OPENFG_LOG");
            overridePath && *overridePath) {
            path = overridePath;
        } else if (const char* state = std::getenv("XDG_STATE_HOME");
                   state && *state) {
            path = std::filesystem::path(state) / "openfg" / "layer.log";
        } else if (const char* home = std::getenv("HOME"); home && *home) {
            path = std::filesystem::path(home) / ".local" / "state" /
                "openfg" / "layer.log";
        } else {
            return;
        }

        std::error_code ec;
        if (path.has_parent_path())
            std::filesystem::create_directories(path.parent_path(), ec);
        g_log = std::fopen(path.string().c_str(), "a");
        if (g_log)
            std::fprintf(stderr, "%s debug log: %s\n", TAG, path.string().c_str());
    }

    bool enabled() {
        static const bool value = [] {
            openLog();
            const auto& result = layerConfig();
            if (!result.error.empty()) {
                logLine("%s config error: %s\n", TAG, result.error.c_str());
                return false;
            }
            for (const auto& warning : result.warnings)
                std::fprintf(stderr, "%s warning: %s\n", TAG, warning.c_str());
            if (!result.config.enabled)
                return false;
            if (!result.profile) {
                // An explicit launch-option config/enable request still
                // applies to this process. Otherwise auto-start only saved
                // games (games.json), video players and per-game profiles.
                const char* explicitConfig = std::getenv("OPENFG_CONFIG");
                const char* explicitEnable = std::getenv("OPENFG_ENABLE");
                const bool explicitRequest =
                    (explicitConfig && *explicitConfig) ||
                    (explicitEnable && *explicitEnable);
                if (!explicitRequest) {
                    const auto names = openfg::config::processNames();
                    if (!openfg::config::savedGameMatches(names) &&
                        !openfg::config::matchesVideoProfile(
                            result.config, names)) {
                        if (result.config.debug)
                            std::fprintf(stderr, "%s process is not a saved "
                                "game, profile or video player\n", TAG);
                        return false;
                    }
                }
            }
            return true;
        }();
        return value;
    }

    /// Effective settings for this process: config defaults overlaid with the
    /// live runtime control file. Only the layer's present thread calls this
    /// (under g_mutex).
    struct LiveSettings {
        bool overlay{false};
        bool paused{false};
        bool benchmark{false};
        unsigned multiplier{2};
        double fillFps{0.0};
        unsigned targetFps{0};
        int maxPresentedFps{0};
        bool capped{false};
        unsigned minSourceFps{0};
        bool latencyGovernor{false};
        openfg::config::OverlayOptions overlayOptions;
        bool controlMatches{false};
        bool attachedSet{false};
        bool attached{false};
    };

    LiveSettings liveSettings() {
        static LiveSettings cached;
        static bool haveCached{false};
        static std::chrono::steady_clock::time_point lastCheck{};
        const auto now = std::chrono::steady_clock::now();
        if (haveCached &&
            now - lastCheck < std::chrono::milliseconds(200))
            return cached;
        lastCheck = now;

        static openfg::config::Config liveConfig = activeConfig();
        static auto lastConfigReload = std::chrono::steady_clock::time_point{};
        if (lastConfigReload == std::chrono::steady_clock::time_point{} ||
            now - lastConfigReload >= std::chrono::milliseconds(500)) {
            lastConfigReload = now;
            const auto reloaded = openfg::config::reloadProcessConfig();
            if (reloaded.error.empty()) {
                static const auto names = openfg::config::processNames();
                liveConfig = openfg::config::withVideoProfile(
                    reloaded.config, names);
            }
        }
        const auto& config = liveConfig;
        LiveSettings next;
        next.overlay = config.overlay;
        next.paused = false;
        next.benchmark = config.benchmark;
        next.multiplier = std::clamp(config.multiplier, 2u, 4u);
        next.fillFps = config.fillFps;
        next.targetFps = config.targetFps;
        next.maxPresentedFps = config.maxPresentedFps;
        next.capped = config.pacing == "capped";
        next.minSourceFps = config.minSourceFps;
        next.latencyGovernor = config.latencyGovernor;
        next.overlayOptions = config.overlayOptions;

        openfg::control::State control;
        if (openfg::control::load(openfg::control::defaultPath(), control) &&
            (control.pid == 0 ||
             control.pid == static_cast<unsigned>(::getpid()))) {
            next.controlMatches = true;
            if (control.attached) {
                next.attachedSet = true;
                next.attached = *control.attached;
            }
            if (control.overlay)
                next.overlay = *control.overlay;
            if (control.paused)
                next.paused = *control.paused;
            if (control.benchmark)
                next.benchmark = *control.benchmark;
            if (control.multiplier)
                next.multiplier = *control.multiplier;
            if (control.fillFps)
                next.fillFps = static_cast<double>(*control.fillFps);
            if (control.targetFps)
                next.targetFps = *control.targetFps;
            if (control.maxPresentedFps)
                next.maxPresentedFps = *control.maxPresentedFps;
            if (control.overlayPosition)
                next.overlayOptions.position = *control.overlayPosition;
            if (control.overlayMargin)
                next.overlayOptions.margin = *control.overlayMargin;
            if (control.overlayOpacity)
                next.overlayOptions.opacity = *control.overlayOpacity;
            if (control.overlaySize)
                next.overlayOptions.size = *control.overlaySize;
            if (control.overlayFont)
                next.overlayOptions.font = *control.overlayFont;
            if (control.overlayDetail)
                next.overlayOptions.detail = *control.overlayDetail;
            if (control.overlayTheme)
                next.overlayOptions.theme = *control.overlayTheme;
            if (control.overlaySingleLine)
                next.overlayOptions.singleLine = *control.overlaySingleLine;
            if (control.overlayItems)
                next.overlayOptions.items = *control.overlayItems;
        }

        const bool changed = haveCached &&
            (cached.overlay != next.overlay || cached.paused != next.paused ||
             cached.benchmark != next.benchmark ||
             cached.multiplier != next.multiplier ||
             cached.fillFps != next.fillFps ||
             cached.targetFps != next.targetFps ||
             cached.maxPresentedFps != next.maxPresentedFps ||
             cached.minSourceFps != next.minSourceFps ||
             cached.latencyGovernor != next.latencyGovernor ||
             cached.overlayOptions != next.overlayOptions ||
             cached.controlMatches != next.controlMatches ||
             cached.attachedSet != next.attachedSet ||
             cached.attached != next.attached);
        if (changed && config.debug) {
            logLine("%s control: attached=%s overlay=%s paused=%s benchmark=%s "
                "multiplier=%ux fill=%u target=%u max_presented=%d "
                "min_source=%u governor=%s\n", TAG,
                next.controlMatches && next.attachedSet
                    ? (next.attached ? "on" : "off") : "config",
                next.overlay ? "on" : "off",
                next.paused ? "yes" : "no",
                next.benchmark ? "on" : "off", next.multiplier,
                static_cast<int>(next.fillFps), next.targetFps,
                next.maxPresentedFps, next.minSourceFps,
                next.latencyGovernor ? "on" : "off");
        }
        cached = next;
        haveCached = true;
        return cached;
    }

    /// Config-enabled (filter/profile) unless the runtime control explicitly
    /// attaches or detaches this process.
    bool activeNow(const LiveSettings& live) {
        if (live.controlMatches && live.attachedSet)
            return live.attached;
        return enabled();
    }

    openfg_layer::OverlayInfo overlayInfo(
        const openfg::config::Config& config,
        const LiveSettings& live,
        bool generating,
        double overheadMs,
        bool vrrCapable,
        bool vrrEnabled,
        bool graphicsQueue
    ) {
        openfg_layer::OverlayInfo info;
        info.enabled = live.overlay && graphicsQueue;
        info.paused = live.paused;
        info.generating = generating;
        info.performanceMode = config.performanceMode;
        info.videoSafe = config.videoSafe;
        info.crossGpu = config.crossGpu;
        info.vrrCapable = vrrCapable;
        info.vrrEnabled = vrrEnabled;
        info.multiplier = live.multiplier;
        info.fillFps = static_cast<int>(live.fillFps);
        info.targetFps = live.targetFps;
        info.maxPresentedFps = live.maxPresentedFps;
        info.overheadMs = overheadMs;
        info.generator = config.generator;
        info.pacing = live.capped ? "capped" : "adaptive";
        return info;
    }

    bool hasExtension(
        const LayerDeviceFns& fns,
        const char* name
    ) {
        uint32_t count{0};
        if (fns.enumerateDeviceExtensions(fns.physdev, nullptr, &count, nullptr) != VK_SUCCESS)
            return false;
        std::vector<VkExtensionProperties> extensions(count);
        if (fns.enumerateDeviceExtensions(fns.physdev, nullptr, &count, extensions.data()) != VK_SUCCESS)
            return false;
        for (const auto& ext : extensions) {
            if (std::strcmp(ext.extensionName, name) == 0)
                return true;
        }
        return false;
    }

    uint32_t findMemoryType(
        const LayerDeviceFns& fns,
        uint32_t typeBits,
        bool hostVisible
    ) {
        VkPhysicalDeviceMemoryProperties props{};
        fns.getPhysDevMemoryProperties(fns.physdev, &props);

        int fallback{-1};
        for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
            if ((typeBits & (1u << i)) == 0)
                continue;
            const auto flags = props.memoryTypes[i].propertyFlags;
            if (hostVisible) {
                if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0 ||
                    (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
                    continue;
            }
            if (!hostVisible && (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                return i;
            if (fallback < 0)
                fallback = static_cast<int>(i);
        }
        return fallback < 0 ? 0u : static_cast<uint32_t>(fallback);
    }

    bool pullCrossRequested() {
        static const bool value = [] {
            const char* text = std::getenv("OPENFG_CROSS_PULL");
            return text && *text && std::strcmp(text, "0") != 0;
        }();
        return value;
    }

    bool createExportedImage(
        const LayerDeviceFns& fns,
        VkExtent2D extent,
        VkFormat format,
        uint32_t layers,
        VkImageUsageFlags usage,
        VkImage& image,
        VkDeviceMemory& memory,
        int& fd,
        std::string& error
    ) {
        VkExternalMemoryImageCreateInfo external{};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkImageCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        info.pNext = &external;
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = format;
        info.extent = { extent.width, extent.height, 1 };
        info.mipLevels = 1;
        info.arrayLayers = layers;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_LINEAR;
        info.usage = usage;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (fns.createImage(fns.device, &info, nullptr, &image) != VK_SUCCESS) {
            error = "failed to create exported shared image";
            return false;
        }
        VkMemoryRequirements requirements{};
        fns.getImageMemoryRequirements(fns.device, image, &requirements);

        VkExportMemoryAllocateInfo exportInfo{};
        exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
        exportInfo.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.pNext = &exportInfo;
        dedicated.image = image;

        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.pNext = &dedicated;
        alloc.allocationSize = requirements.size;
        alloc.memoryTypeIndex = findMemoryType(
            fns, requirements.memoryTypeBits, false);
        if (fns.allocateMemory(fns.device, &alloc, nullptr, &memory) !=
            VK_SUCCESS) {
            fns.destroyImage(fns.device, image, nullptr);
            image = VK_NULL_HANDLE;
            error = "failed to allocate exported shared image memory";
            return false;
        }
        if (fns.bindImageMemory(fns.device, image, memory, 0) != VK_SUCCESS) {
            fns.freeMemory(fns.device, memory, nullptr);
            fns.destroyImage(fns.device, image, nullptr);
            memory = VK_NULL_HANDLE;
            image = VK_NULL_HANDLE;
            error = "failed to bind exported shared image memory";
            return false;
        }
        VkMemoryGetFdInfoKHR getFd{};
        getFd.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
        getFd.memory = memory;
        getFd.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        if (!fns.getMemoryFd ||
            fns.getMemoryFd(fns.device, &getFd, &fd) != VK_SUCCESS ||
            fd < 0) {
            fns.freeMemory(fns.device, memory, nullptr);
            fns.destroyImage(fns.device, image, nullptr);
            memory = VK_NULL_HANDLE;
            image = VK_NULL_HANDLE;
            fd = -1;
            error = "failed to export shared image DMA-BUF descriptor";
            return false;
        }
        return true;
    }

    std::string devicePciAddress(const LayerDeviceFns& fns) {
        if (!fns.getPhysDevProperties2 ||
            !hasExtension(fns, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME))
            return {};

        VkPhysicalDevicePCIBusInfoPropertiesEXT pci{};
        pci.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT;

        VkPhysicalDeviceProperties2 props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        props.pNext = &pci;
        fns.getPhysDevProperties2(fns.physdev, &props);

        if (!(pci.pciDomain || pci.pciBus || pci.pciDevice || pci.pciFunction))
            return {};
        char buffer[64]{};
        std::snprintf(buffer, sizeof(buffer), "%04x:%02x:%02x.%x",
            pci.pciDomain, pci.pciBus, pci.pciDevice, pci.pciFunction);
        return buffer;
    }

    std::string identifyPhysicalDevice(const LayerDeviceFns& fns, const std::string& requested) {
        if (!requested.empty() && requested != "auto")
            return requested;

        const std::string pci = devicePciAddress(fns);
        if (!pci.empty())
            return pci;

        VkPhysicalDeviceProperties2 props{};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        if (fns.getPhysDevProperties2)
            fns.getPhysDevProperties2(fns.physdev, &props);

        if (hasExtension(fns, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME))
            logLine("%s PCI bus info is empty; using the device name\n", TAG);
        return props.properties.deviceName;
    }

    using SemaphoreArray = std::array<VkSemaphore, openfg::kMaxInterpolatedFrames>;
    using CommandArray = std::array<VkCommandBuffer, openfg::kMaxInterpolatedFrames>;

    // Present semaphores are tied to the swapchain image they were used with.
    // Re-signalling a binary semaphore before the presentation engine has
    // consumed its previous wait is invalid; indexing by the application's
    // image gives each semaphore a full swapchain rotation to be consumed.
    struct ImageSync {
        VkSemaphore sourceDone{};
        SemaphoreArray acquire{};
        SemaphoreArray copyDone{};
    };

    // 0.1 ms buckets up to 1000 ms; the last bucket also catches longer
    // stalls. A histogram keeps the session summary cheap to compute.
    constexpr size_t kLatencyBins = 10001;

    struct AdaptiveState {
        std::chrono::steady_clock::time_point lastPresent{};
        std::chrono::steady_clock::time_point aboveSince{};
        std::chrono::steady_clock::time_point belowSince{};
        double intervalMs{};
        double overheadMs{};
        std::chrono::steady_clock::time_point reportTime{};
        uint64_t reportPresents{};
        uint64_t reportGenerated{};
        std::deque<std::pair<uint64_t, std::chrono::steady_clock::time_point>>
            pendingPresents;
        std::vector<double> presentLatencies;
        std::vector<double> frameIntervals;
        double reportGeneratingMs{};
        double reportNativeMs{};
        double reportOverheadSum{};
        uint64_t reportOverheadSamples{};
        double reportSourceMs{};
        double reportGenerateMs{};
        double reportCopyMs{};
        double reportPresentMs{};
        uint64_t reportPathSamples{};
        uint64_t timingPropsCounter{};
        uint64_t timingRefreshDuration{};
        uint64_t timingRefreshInterval{};
        bool timingStageLogged{};
        bool timingErrorLogged{};

        // Totals since the first present, reported every 30 seconds and at
        // device teardown. These survive swapchain recreation.
        std::chrono::steady_clock::time_point sessionStart{};
        std::chrono::steady_clock::time_point lastSessionReport{};
        uint64_t sessionPresents{};
        uint64_t sessionGenerated{};
        double sessionGeneratingMs{};
        double sessionNativeMs{};
        double sessionOverheadSum{};
        uint64_t sessionOverheadSamples{};
        std::array<uint32_t, kLatencyBins> sessionLatencyBins{};
        std::array<uint32_t, kLatencyBins> sessionFrameBins{};
        uint64_t sessionLatencySamples{};
        uint64_t sessionFrameSamples{};

        std::chrono::steady_clock::time_point generationRequested{};
        bool firstFramePending{false};
        bool generating{false};
        bool resetPending{false};

        openfg_layer::FractionalPacer fillPacer;
        std::chrono::steady_clock::time_point fillLast{};
        bool pausedReset{false};
        openfg_layer::LatencyGovernor governor;
        uint32_t lastGenerated{};

        // Lightweight live status counters, independent of debug logging.
        std::chrono::steady_clock::time_point statusStart{};
        std::chrono::steady_clock::time_point statusLast{};
        uint64_t statusPresents{};
        uint64_t statusGenerated{};
        bool statusWritten{false};
    };

    struct FgState {
        const LayerDeviceFns* fns{};
        VkDevice device{};
        VkSwapchainKHR swapchain{};
        VkExtent2D extent{};
        uint32_t queueFamily{};
        std::shared_ptr<openfg_layer::GeneratorInstance> instance;
        std::unique_ptr<openfg_layer::GeneratorContext> context;

        VkImage source{};
        VkDeviceMemory sourceMemory{};
        VkImage destination{};
        VkDeviceMemory destinationMemory{};
        VkSemaphore sync{};

        VkCommandPool pool{};
        VkCommandBuffer sourceCmd{};
        CommandArray destinationCmds{};
        std::vector<ImageSync> imageSync;
        VkFence fence{};
        bool fencePending{};
        bool afterSkip{};

        uint64_t syncValue{};
        uint32_t iteration{};
        uint32_t multiplier{2};
        double displayRefresh{};
        bool vrrCapable{};
        bool vrrEnabled{};
        std::string displayCard;
        uint32_t displayConnectorId{};
        uint32_t displayCrtcId{};
        std::chrono::steady_clock::time_point vrrRefresh{};
        VkFormat colorFormat{VK_FORMAT_R8G8B8A8_UNORM};
        bool crossGpu{};
        bool pullCross{};
        bool timingLogged{};
        bool ready{};
        bool failed{};
        bool wasActive{};
        bool queueGraphicsChecked{};
        bool queueGraphics{true};
        bool queueWarningLogged{};
        std::string error;
        openfg_layer::Overlay overlay;
        AdaptiveState adaptive;

        // Overlay-only path: draws the HUD without starting the generator.
        VkCommandPool overlayPool{};
        VkCommandBuffer overlayCmd{};
        VkFence overlayFence{};
        bool overlayFencePending{};
        std::vector<VkSemaphore> overlayDone;

        // Experimental deferred real-frame presentation worker.
        std::unique_ptr<openfg_layer::PacedPresenter> paced;
        bool pacedFallbackLogged{};

        // Last live values applied to this swapchain state.
        bool appliedLive{false};
        unsigned appliedMultiplier{2};
        double appliedFillFps{0.0};
        unsigned appliedTargetFps{0};
        int appliedMaxPresentedFps{0};
    };

    std::mutex g_mutex;
    bool g_sessionLogged{};
    // A backend instance is per application device; frame-generation state is
    // per swapchain so applications with more than one swapchain do not
    // destroy and recreate the context on every present.
    std::map<VkDevice, std::map<std::string,
        std::shared_ptr<openfg_layer::GeneratorInstance>>> g_instances;
    std::map<VkSwapchainKHR, std::unique_ptr<FgState>> g_states;
    std::map<VkSwapchainKHR, SwapchainInfo> g_swapchains;

    // Benchmark recording is process-wide so swapchain recreation or a live
    // setting reset does not split/overwrite one measurement run.
    struct BenchmarkControl {
        std::unique_ptr<openfg_layer::BenchmarkRecorder> recorder;
        bool failed{};
        std::string csvPath;
        std::string jsonPath;
    };
    BenchmarkControl g_benchmark;

    bool queueSupportsGraphics(const LayerDeviceFns& fns, uint32_t family) {
        if (!fns.getQueueFamilyProperties)
            return false;
        uint32_t count{};
        fns.getQueueFamilyProperties(fns.physdev, &count, nullptr);
        if (family >= count)
            return false;
        std::vector<VkQueueFamilyProperties> properties(count);
        fns.getQueueFamilyProperties(fns.physdev, &count, properties.data());
        return openfg_layer::queueFamilySupportsOverlay(
            properties[family].queueFlags);
    }

    void configureOverlayQueue(FgState& state, const LayerDeviceFns& fns,
        uint32_t queueFamily) {
        if (state.queueGraphicsChecked)
            return;
        state.queueGraphicsChecked = true;
        state.queueGraphics = queueSupportsGraphics(fns, queueFamily);
        if (!state.queueGraphics && !state.queueWarningLogged) {
            state.queueWarningLogged = true;
            logLine("%s present queue family %u does not support graphics; "
                "overlay disabled on this swapchain\n", TAG, queueFamily);
        }
    }

    void closeFd(int fd) {
        if (fd >= 0)
            ::close(fd);
    }

    void setError(FgState& state, std::string message) {
        state.error = std::move(message);
        state.failed = true;
        logLine("%s %s\n", TAG, state.error.c_str());
    }

    void destroyState(FgState& state) {
        if (state.paced) {
            state.paced->stop();
            state.paced.reset();
        }
        if (!state.fns)
            return;
        const auto& fns = *state.fns;
        if (fns.deviceWaitIdle)
            fns.deviceWaitIdle(fns.device);
        if (state.fencePending && fns.waitForFences && state.fence) {
            fns.waitForFences(fns.device, 1, &state.fence, VK_TRUE, UINT64_MAX);
            state.fencePending = false;
        }
        if (state.pullCross && state.context)
            state.context.reset();

        if (fns.destroySemaphore) {
            for (VkSemaphore sem : state.overlayDone) {
                if (sem)
                    fns.destroySemaphore(fns.device, sem, nullptr);
            }
            for (const ImageSync& sync : state.imageSync) {
                if (sync.sourceDone)
                    fns.destroySemaphore(fns.device, sync.sourceDone, nullptr);
                for (VkSemaphore sem : sync.acquire) {
                    if (sem)
                        fns.destroySemaphore(fns.device, sem, nullptr);
                }
                for (VkSemaphore sem : sync.copyDone) {
                    if (sem)
                        fns.destroySemaphore(fns.device, sem, nullptr);
                }
            }
            if (state.sync)
                fns.destroySemaphore(fns.device, state.sync, nullptr);
        }
        state.overlay.destroy(fns);
        state.overlayFencePending = false;
        if (fns.destroyFence && state.overlayFence)
            fns.destroyFence(fns.device, state.overlayFence, nullptr);
        if (fns.destroyFence && state.fence)
            fns.destroyFence(fns.device, state.fence, nullptr);
        if (fns.destroyCommandPool && state.overlayPool)
            fns.destroyCommandPool(fns.device, state.overlayPool, nullptr);
        if (fns.destroyCommandPool && state.pool)
            fns.destroyCommandPool(fns.device, state.pool, nullptr);
        if (fns.destroyImage) {
            if (state.source)
                fns.destroyImage(fns.device, state.source, nullptr);
            if (state.destination)
                fns.destroyImage(fns.device, state.destination, nullptr);
        }
        if (fns.freeMemory) {
            if (state.sourceMemory)
                fns.freeMemory(fns.device, state.sourceMemory, nullptr);
            if (state.destinationMemory)
                fns.freeMemory(fns.device, state.destinationMemory, nullptr);
        }

        // Destroy the context (and its exported images/semaphores) but keep
        // the backend instance. Destroying the backend VkDevice while the
        // application still has imports from it can wedge RADV, and swapchain
        // recreation happens while the application device is very much alive.
        state.context.reset();
    }

    /// Tears down per-swapchain resources. The backend instance is owned by
    /// g_instances and survives for the lifetime of the application device.
    void resetState(FgState& state) {
        auto adaptive = std::move(state.adaptive);
        adaptive.governor.reset();
        adaptive.lastGenerated = 0;
        destroyState(state);
        // Keep the overlay's rate window and last FPS text across generator
        // start/stop and live-setting resets so the HUD does not blink back to
        // "0 real + 0 gen".
        auto overlay = state.overlay;
        state = FgState{};
        state.adaptive = std::move(adaptive);
        state.overlay = std::move(overlay);
    }

    bool waitPendingFence(
        const LayerDeviceFns& fns,
        VkFence& fence,
        bool& pending
    ) {
        if (!pending || !fence)
            return true;
        if (!fns.waitForFences || !fns.resetFences)
            return false;
        if (fns.waitForFences(fns.device, 1, &fence, VK_TRUE, UINT64_MAX) !=
            VK_SUCCESS)
            return false;
        if (fns.resetFences(fns.device, 1, &fence) != VK_SUCCESS)
            return false;
        pending = false;
        return true;
    }

    size_t latencyBin(double ms) {
        if (!(ms > 0.0))
            return 0;
        const double scaled = ms * 10.0;
        if (scaled >= static_cast<double>(kLatencyBins - 1))
            return kLatencyBins - 1;
        return static_cast<size_t>(scaled);
    }

    double histogramPercentile(
        const std::array<uint32_t, kLatencyBins>& bins,
        uint64_t total,
        double fraction
    ) {
        if (total == 0)
            return 0.0;
        const uint64_t target = static_cast<uint64_t>(
            fraction * static_cast<double>(total - 1));
        uint64_t seen = 0;
        for (size_t i = 0; i < bins.size(); i++) {
            seen += bins[i];
            if (seen > target)
                return static_cast<double>(i) / 10.0;
        }
        return static_cast<double>(bins.size() - 1) / 10.0;
    }

    double samplePercentile(const std::vector<double>& samples, double fraction) {
        if (samples.empty())
            return 0.0;
        auto sorted = samples;
        std::sort(sorted.begin(), sorted.end());
        const size_t index = std::min(sorted.size() - 1,
            static_cast<size_t>(fraction * static_cast<double>(sorted.size() - 1)));
        return sorted[index];
    }

    void recordOverhead(AdaptiveState& adaptive, double ms) {
        adaptive.overheadMs = ms;
        adaptive.reportOverheadSum += ms;
        adaptive.reportOverheadSamples++;
    }

    void stopBenchmark() {
        if (!g_benchmark.recorder)
            return;
        const auto now = std::chrono::steady_clock::now();
        const auto live = g_benchmark.recorder->live(now);
        const std::string jsonPath = g_benchmark.recorder->jsonPath();
        const bool written = g_benchmark.recorder->finish(now);
        if (activeConfig().debug || !written) {
            logLine("%s benchmark: %s (%llu samples, %llu generated)\n", TAG,
                written ? jsonPath.c_str() : "summary write failed",
                static_cast<unsigned long long>(live.sessionSamples),
                static_cast<unsigned long long>(live.sessionGenerated));
        }
        g_benchmark.recorder.reset();
        g_benchmark.failed = false;
    }

    void startBenchmark(const SwapchainInfo& swapInfo,
        const openfg::config::Config& config, const LiveSettings& live) {
        auto recorder = std::make_unique<openfg_layer::BenchmarkRecorder>();
        openfg_layer::BenchmarkMetadata metadata;
        metadata.pid = static_cast<unsigned>(::getpid());
        metadata.process = processLabel();
        metadata.display = swapInfo.displayConnector;
        metadata.displayRefresh = swapInfo.displayRefresh;
        metadata.width = swapInfo.extent.width;
        metadata.height = swapInfo.extent.height;
        metadata.generator = config.generator;
        metadata.performanceMode = config.performanceMode;
        metadata.videoSafe = config.videoSafe;
        metadata.crossGpu = config.crossGpu;
        metadata.vrrCapable = swapInfo.vrrCapable;
        metadata.vrrEnabled = swapInfo.vrrEnabled;
        metadata.multiplier = live.multiplier;
        metadata.fillFps = live.fillFps;
        metadata.targetFps = live.targetFps;
        metadata.maxPresentedFps = live.maxPresentedFps;
        std::string error;
        if (!recorder->start(metadata, activeConfig().benchmarkPath, &error)) {
            if (!g_benchmark.failed)
                logLine("%s benchmark: %s\n", TAG, error.c_str());
            g_benchmark.failed = true;
            return;
        }
        g_benchmark.csvPath = recorder->csvPath();
        g_benchmark.jsonPath = recorder->jsonPath();
        if (config.debug) {
            logLine("%s benchmark: recording %s\n", TAG,
                recorder->csvPath().c_str());
        }
        g_benchmark.recorder = std::move(recorder);
        g_benchmark.failed = false;
    }

    void syncBenchmark(const SwapchainInfo& swapInfo,
        const openfg::config::Config& config, const LiveSettings& live) {
        if (live.benchmark) {
            if (!g_benchmark.recorder && !g_benchmark.failed)
                startBenchmark(swapInfo, config, live);
        } else {
            g_benchmark.failed = false;
            if (g_benchmark.recorder)
                stopBenchmark();
        }
    }

    struct BenchmarkFrameScope {
        FgState* state{};
        const LiveSettings* live{};
        openfg_layer::BenchmarkSample sample;
        std::chrono::steady_clock::time_point started{};

        ~BenchmarkFrameScope() {
            if (!state || !g_benchmark.recorder || !live)
                return;
            sample.generating = state->adaptive.generating;
            sample.multiplier = live->multiplier;
            sample.fillFps = live->fillFps;
            const auto now = std::chrono::steady_clock::now();
            sample.overheadMs = std::chrono::duration<double, std::milli>(
                now - started).count();
            g_benchmark.recorder->record(now, sample);
        }
    };

    void resetFill(AdaptiveState& adaptive) {
        adaptive.fillLast = {};
        adaptive.fillPacer.reset();
    }

    bool shouldGenerate(
        FgState& state,
        const openfg::config::Config& config,
        const LiveSettings& live
    ) {
        using namespace std::chrono;
        const auto now = steady_clock::now();
        auto& adaptive = state.adaptive;

        if (live.paused) {
            if (!adaptive.pausedReset) {
                // Reset on resume so the first generated pair starts from a
                // fresh real frame instead of the one before the pause.
                adaptive.pausedReset = true;
                adaptive.resetPending = true;
                resetFill(adaptive);
                adaptive.aboveSince = {};
                adaptive.belowSince = {};
            }
            return false;
        }
        adaptive.pausedReset = false;

        if (adaptive.lastPresent != steady_clock::time_point{}) {
            const double dt = duration<double, std::milli>(now - adaptive.lastPresent).count();
            if (dt > 500.0) {
                // Loading screen or a long stall: start over instead of
                // concluding that the game suddenly runs at 2 fps.
                adaptive.intervalMs = 0.0;
                adaptive.aboveSince = {};
                adaptive.belowSince = {};
                adaptive.lastPresent = now;
                if (config.generator == "off")
                    adaptive.generating = false;
                return adaptive.generating;
            }
            adaptive.frameIntervals.push_back(dt);
            if (adaptive.generating)
                adaptive.reportGeneratingMs += dt;
            else
                adaptive.reportNativeMs += dt;
            adaptive.intervalMs = adaptive.intervalMs <= 0.0
                ? dt
                : adaptive.intervalMs * 0.9 + dt * 0.1;
        }
        adaptive.lastPresent = now;

        if (config.generator == "off") {
            adaptive.generating = false;
            return false;
        }

        // Estimate the application's native rate once per frame. While
        // generation is active, the measured interval includes the layer's
        // copy/generate/present work, so subtract the previous frame's
        // overhead.
        double measuredFps = 0.0;
        if (adaptive.intervalMs > 0.0) {
            double sampleMs = adaptive.intervalMs;
            if (adaptive.generating && adaptive.overheadMs > 0.0 &&
                adaptive.overheadMs < sampleMs * 0.9)
                sampleMs -= adaptive.overheadMs;
            if (sampleMs < 1.0)
                sampleMs = 1.0;
            measuredFps = 1000.0 / sampleMs;
        }

        if (openfg_layer::sourceBelowFloor(measuredFps, live.minSourceFps)) {
            if (adaptive.generating) {
                adaptive.generating = false;
                adaptive.firstFramePending = false;
                adaptive.resetPending = true;
                adaptive.aboveSince = {};
                adaptive.belowSince = {};
                resetFill(adaptive);
                if (config.debug) {
                    logLine("%s adaptive: stop generating (%.1f fps below "
                        "min source floor %u)\n", TAG, measuredFps,
                        live.minSourceFps);
                }
            }
            return false;
        }

        const bool capped = live.capped;
        const openfg_layer::PacingPlan plan = openfg_layer::resolvePacing(
            state.displayRefresh, live.fillFps, live.maxPresentedFps,
            live.multiplier, live.targetFps, capped);
        const double target = plan.gateSourceFps;
        if (target <= 0.0) {
            adaptive.generating = true;
            return true;
        }

        // Fill targets use a tight hysteresis around the presented target;
        // manual and integer-cap gates keep their historical bands. A capped
        // source sits at the gate, so its tolerance is a little wider.
        const double startThreshold = plan.startThresholdFps;
        const double stopThreshold = plan.stopThresholdFps;

        auto startGenerating = [&](double fps, const char* mode, double dwellMs) {
            adaptive.generating = true;
            adaptive.resetPending = true;
            adaptive.firstFramePending = true;
            adaptive.generationRequested = now;
            adaptive.aboveSince = {};
            adaptive.belowSince = {};
            if (config.debug) {
                if (dwellMs >= 0.0) {
                    logLine("%s adaptive: start generating (%s, %.1f fps, "
                        "target %.1f, dwell %.0f ms)\n", TAG, mode, fps,
                        target, dwellMs);
                } else {
                    logLine("%s adaptive: start generating (%s, %.1f fps, "
                        "target %.1f)\n", TAG, mode, fps, target);
                }
            }
        };

        if (adaptive.intervalMs <= 0.0) {
            // Capped mode trusts the application-side cap: start on the
            // first present instead of waiting for a measured interval.
            if (capped && !adaptive.generating) {
                startGenerating(0.0, "capped mode, first frame", -1.0);
                return true;
            }
            return adaptive.generating;
        }

        const double fps = measuredFps;

        if (adaptive.generating) {
            // Ignore the first few presents after a start: decoder/engine
            // startup can produce one very short interval that looks like an
            // over-refresh burst and would only generate log noise.
            const bool justStarted =
                adaptive.generationRequested != steady_clock::time_point{} &&
                now - adaptive.generationRequested < milliseconds(200);
            if (justStarted) {
                adaptive.aboveSince = {};
            } else if (fps > stopThreshold) {
                if (adaptive.aboveSince == steady_clock::time_point{}) {
                    adaptive.aboveSince = now;
                    // Capped mode is expected to sit near the cap; crossing
                    // logs there would only show measurement jitter.
                    if (config.debug && !capped)
                        logLine("%s adaptive: above stop threshold (%.1f fps, "
                            "target %.1f, stop %.1f)\n", TAG, fps, target,
                            stopThreshold);
                }
                if (now - adaptive.aboveSince >= seconds(1)) {
                    adaptive.generating = false;
                    adaptive.firstFramePending = false;
                    const double dwellMs = duration<double, std::milli>(
                        now - adaptive.aboveSince).count();
                    adaptive.aboveSince = {};
                    adaptive.belowSince = {};
                    if (config.debug)
                        logLine("%s adaptive: stop generating (%.1f fps, target %.1f, "
                            "dwell %.0f ms)\n", TAG, fps, target, dwellMs);
                }
            } else {
                if (adaptive.aboveSince != steady_clock::time_point{} &&
                    config.debug && !capped)
                    logLine("%s adaptive: stop cancelled (%.1f fps, target %.1f)\n",
                        TAG, fps, target);
                adaptive.aboveSince = {};
            }
        } else if (capped) {
            // No start dwell: the source is expected to be capped, so a
            // measured rate below the cap is enough to begin immediately.
            if (fps < startThreshold) {
                startGenerating(fps, "capped mode", -1.0);
                return true;
            }
        } else {
            // A manual target starts with 5% headroom. The presented cap is a
            // physical limit, so generation should start when the source is
            // at the cap (30 fps on 60 Hz, for example); a tiny tolerance
            // absorbs measurement jitter.
            if (fps < startThreshold) {
                if (adaptive.belowSince == steady_clock::time_point{}) {
                    adaptive.belowSince = now;
                    if (config.debug)
                        logLine("%s adaptive: below start threshold (%.1f fps, "
                            "target %.1f, start %.1f)\n", TAG, fps, target,
                            startThreshold);
                }
                if (now - adaptive.belowSince >= seconds(1)) {
                    const double dwellMs = duration<double, std::milli>(
                        now - adaptive.belowSince).count();
                    startGenerating(fps, "adaptive", dwellMs);
                }
            } else {
                if (adaptive.belowSince != steady_clock::time_point{} &&
                    config.debug)
                    logLine("%s adaptive: start cancelled (%.1f fps, target %.1f)\n",
                        TAG, fps, target);
                adaptive.belowSince = {};
            }
        }
        return adaptive.generating;
    }

    /// KWin's automatic VRR mode only sets VRR_ENABLED when a fullscreen
    /// window activates it, often after swapchain creation. Refresh the
    /// read-only properties periodically so status/overlay/benchmark follow
    /// the active state without requiring a relaunch.
    void refreshVrrState(FgState& state, bool debug) {
        using namespace std::chrono;
        const auto now = steady_clock::now();
        if (state.vrrRefresh != steady_clock::time_point{} &&
            now - state.vrrRefresh < seconds(2))
            return;
        state.vrrRefresh = now;
        if (state.displayCard.empty() ||
            state.displayConnectorId == 0 ||
            state.displayCrtcId == 0)
            return;
        openfg_layer::DisplayInfo info;
        info.card = state.displayCard;
        info.connectorId = state.displayConnectorId;
        info.crtcId = state.displayCrtcId;
        info.vrrCapable = state.vrrCapable;
        info.vrrEnabled = state.vrrEnabled;
        if (!openfg_layer::refreshDisplayVrr(info))
            return;
        const bool changed = info.vrrCapable != state.vrrCapable ||
            info.vrrEnabled != state.vrrEnabled;
        state.vrrCapable = info.vrrCapable;
        state.vrrEnabled = info.vrrEnabled;
        if (changed && debug) {
            logLine("%s display VRR: %s\n", TAG,
                state.vrrEnabled ? "enabled"
                : state.vrrCapable ? "capable, disabled" : "incapable");
        }
    }

    void maybeWriteStatus(
        FgState& state,
        const openfg::config::Config& config,
        const LiveSettings& live
    ) {
        using namespace std::chrono;
        auto& adaptive = state.adaptive;
        const auto now = steady_clock::now();
        if (!adaptive.statusWritten) {
            adaptive.statusStart = now;
            adaptive.statusLast = now;
        } else {
            const double elapsed =
                duration<double>(now - adaptive.statusLast).count();
            if (elapsed < 1.0)
                return;
        }

        const double elapsed =
            duration<double>(now - adaptive.statusLast).count();
        refreshVrrState(state, config.debug);
        const double appFps = elapsed > 0.0
            ? static_cast<double>(adaptive.statusPresents) / elapsed
            : 0.0;
        const double presentedFps = elapsed > 0.0
            ? static_cast<double>(adaptive.statusPresents +
                  adaptive.statusGenerated) / elapsed
            : 0.0;

        openfg_layer::Status status;
        status.state = live.paused
            ? "paused"
            : (adaptive.generating ? "generating" : "idle");
        status.multiplier = live.multiplier;
        status.appFps = appFps;
        status.presentedFps = presentedFps;
        status.overheadMs = adaptive.overheadMs;
        status.overlay = live.overlay;
        status.paused = live.paused;
        status.fillFps = live.fillFps;
        status.targetFps = live.targetFps;
        status.maxPresentedFps = live.maxPresentedFps;
        status.generator = config.generator;
        status.performanceMode = config.performanceMode;
        status.vrrCapable = state.vrrCapable;
        status.vrrEnabled = state.vrrEnabled;
        if (g_benchmark.recorder) {
            const auto bench = g_benchmark.recorder->live(now);
            status.benchmark = true;
            status.benchmarkCsv = bench.csvPath;
            status.benchmarkJson = bench.jsonPath;
            status.benchmarkSamples =
                static_cast<unsigned long long>(bench.sessionSamples);
            status.benchmarkAppFps = bench.rolling.appFps;
            status.benchmarkPresentedFps = bench.rolling.presentedFps;
            status.benchmarkP50Ms = bench.rolling.frameP50Ms;
            status.benchmarkP95Ms = bench.rolling.frameP95Ms;
            status.benchmarkP99Ms = bench.rolling.frameP99Ms;
            status.benchmarkLow1Fps = bench.rolling.low1Fps;
            status.benchmarkLow01Fps = bench.rolling.low01Fps;
            status.benchmarkJitterMs = bench.rolling.jitterMs;
            status.benchmarkOverheadMs = bench.rolling.overheadMeanMs;
            status.benchmarkOverheadP95Ms = bench.rolling.overheadP95Ms;
            g_benchmark.recorder->maybeCheckpoint(now);
        } else {
            status.benchmark = false;
            status.benchmarkCsv = g_benchmark.csvPath;
            status.benchmarkJson = g_benchmark.jsonPath;
        }
        openfg_layer::writeStatus(status);

        adaptive.statusLast = now;
        adaptive.statusPresents = 0;
        adaptive.statusGenerated = 0;
        adaptive.statusWritten = true;
    }

    /// Frames to insert before this one so that real and generated frames
    /// together reach `fillTargetFps`. The fraction a frame leaves over is
    /// carried to the next frame; a stall resets instead of bursting.
    uint32_t fillCount(AdaptiveState& adaptive, double fillTargetFps,
        uint32_t most) {
        using namespace std::chrono;
        const auto now = steady_clock::now();
        const auto last = std::exchange(adaptive.fillLast, now);
        const double elapsed = duration<double>(now - last).count();
        if (last == steady_clock::time_point{} || elapsed > 0.5) {
            adaptive.fillPacer.reset();
            return 0;
        }
        return adaptive.fillPacer.update(elapsed, fillTargetFps, most);
    }

    bool importImage(
        FgState& state,
        int fd,
        uint32_t layers,
        bool destination
    ) {
        const auto& fns = *state.fns;
        const VkExternalMemoryHandleTypeFlagBits handleType = state.crossGpu
            ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
            : VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;

        VkExternalMemoryImageCreateInfo external{};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        external.handleTypes = handleType;

        VkImageCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        info.pNext = &external;
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = state.colorFormat;
        info.extent = { state.extent.width, state.extent.height, 1 };
        info.mipLevels = 1;
        info.arrayLayers = layers;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = state.crossGpu ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
        info.usage = destination
            ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT
            : VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VkImage image{};
        if (fns.createImage(fns.device, &info, nullptr, &image) != VK_SUCCESS) {
            // A successful import transfers ownership to Vulkan. Until then
            // the descriptor is ours and would leak.
            closeFd(fd);
            setError(state, "failed to create imported image");
            return false;
        }

        VkMemoryRequirements requirements{};
        fns.getImageMemoryRequirements(fns.device, image, &requirements);

        // A DMA-BUF import must use a memory type compatible with the handle.
        if (state.crossGpu && fns.getMemoryFdProperties) {
            VkMemoryFdPropertiesKHR properties{};
            properties.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR;
            if (fns.getMemoryFdProperties(
                    fns.device, handleType, fd, &properties) == VK_SUCCESS) {
                requirements.memoryTypeBits &= properties.memoryTypeBits;
                if (requirements.memoryTypeBits == 0) {
                    closeFd(fd);
                    fns.destroyImage(fns.device, image, nullptr);
                    setError(state, "no compatible memory type for the imported DMA-BUF");
                    return false;
                }
            }
        }

        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.image = image;

        VkImportMemoryFdInfoKHR import{};
        import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
        import.pNext = &dedicated;
        import.handleType = handleType;
        import.fd = fd;

        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.pNext = &import;
        alloc.allocationSize = requirements.size;
        // The image is only accessed by the GPU. Prefer device-local memory;
        // for DMA-BUF the fd properties above already removed invalid types.
        alloc.memoryTypeIndex = findMemoryType(fns, requirements.memoryTypeBits, false);

        VkDeviceMemory memory{};
        if (fns.allocateMemory(fns.device, &alloc, nullptr, &memory) != VK_SUCCESS) {
            closeFd(fd);
            fns.destroyImage(fns.device, image, nullptr);
            setError(state, "failed to import image memory");
            return false;
        }
        if (fns.bindImageMemory(fns.device, image, memory, 0) != VK_SUCCESS) {
            fns.freeMemory(fns.device, memory, nullptr);
            fns.destroyImage(fns.device, image, nullptr);
            setError(state, "failed to bind imported image memory");
            return false;
        }

        if (destination) {
            state.destination = image;
            state.destinationMemory = memory;
        } else {
            state.source = image;
            state.sourceMemory = memory;
        }
        return true;
    }

    bool importSyncSemaphore(FgState& state, int fd) {
        const auto& fns = *state.fns;

        VkSemaphoreTypeCreateInfo type{};
        type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        type.initialValue = 0;

        VkSemaphoreCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        info.pNext = &type;

        if (fns.createSemaphore(fns.device, &info, nullptr, &state.sync) != VK_SUCCESS) {
            closeFd(fd);
            setError(state, "failed to create timeline semaphore");
            return false;
        }

        VkImportSemaphoreFdInfoKHR import{};
        import.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR;
        import.semaphore = state.sync;
        import.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
        import.fd = fd;
        if (fns.importSemaphoreFd(fns.device, &import) != VK_SUCCESS) {
            closeFd(fd);
            setError(state, "failed to import timeline semaphore");
            return false;
        }
        return true;
    }

    bool createBinarySemaphore(const LayerDeviceFns& fns, VkSemaphore& semaphore) {
        VkSemaphoreCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        return fns.createSemaphore(fns.device, &info, nullptr, &semaphore) == VK_SUCCESS;
    }

    void imageBarrier(
        const LayerDeviceFns& fns,
        VkCommandBuffer cmd,
        VkImage image,
        VkImageLayout oldLayout,
        VkImageLayout newLayout,
        VkAccessFlags srcAccess,
        VkAccessFlags dstAccess,
        uint32_t baseLayer,
        uint32_t layerCount
    );

    bool initializeState(
        FgState& state,
        const LayerDeviceFns& fns,
        const SwapchainInfo& swapchain,
        const LiveSettings& live,
        VkQueue queue
    ) {
        state.fns = &fns;
        state.swapchain = swapchain.swapchain;
        state.extent = swapchain.extent;
        state.queueFamily = swapchain.queueFamily;
        state.multiplier = std::clamp(live.multiplier, 2u, 4u);
        state.crossGpu = activeConfig().crossGpu;

        if (activeConfig().debug)
            logLine("%s swapchain format: %d, colour space: %d\n",
                TAG, static_cast<int>(swapchain.format),
                static_cast<int>(swapchain.colorSpace));

        const bool hdr =
            swapchain.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT ||
            swapchain.colorSpace == VK_COLOR_SPACE_HDR10_HLG_EXT ||
            swapchain.colorSpace == VK_COLOR_SPACE_DOLBYVISION_EXT ||
            swapchain.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
        const bool wide =
            swapchain.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
            swapchain.format == VK_FORMAT_A2B10G10R10_SNORM_PACK32 ||
            swapchain.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32 ||
            swapchain.format == VK_FORMAT_A2R10G10B10_SNORM_PACK32 ||
            swapchain.format == VK_FORMAT_R16G16B16A16_SFLOAT ||
            swapchain.format == VK_FORMAT_R16G16B16A16_UNORM;
        state.colorFormat = (wide || hdr)
            ? VK_FORMAT_R16G16B16A16_SFLOAT
            : VK_FORMAT_R8G8B8A8_UNORM;
        if (wide || hdr)
            std::fprintf(stderr,
                "%s %s swapchain: half-float interpolation path\n", TAG,
                hdr ? "HDR" : "10-bit");

        // FidelityFX optical flow can decode PQ and scRGB before extracting
        // luma. Use the swapchain colour space and the application's HDR
        // metadata when available; other transfers keep the LDR code-value
        // path. This only affects motion estimation luma, not interpolation.
        openfg::HdrTransfer hdrTransfer{};
        if (swapchain.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT ||
            swapchain.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) {
            hdrTransfer.function =
                swapchain.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT
                    ? 1U : 2U;
            hdrTransfer.minLuminance = 0.0F;
            hdrTransfer.maxLuminance = 1000.0F;
            if (swapchain.hasHdrMetadata &&
                swapchain.maxLuminance > 0.0F &&
                swapchain.maxLuminance > swapchain.minLuminance) {
                hdrTransfer.minLuminance =
                    std::max(0.0F, swapchain.minLuminance);
                hdrTransfer.maxLuminance = swapchain.maxLuminance;
            }
            if (activeConfig().debug) {
                logLine("%s HDR luma transfer: %s, %.2f..%.2f nits%s\n",
                    TAG,
                    hdrTransfer.function == 1U ? "PQ" : "scRGB",
                    hdrTransfer.minLuminance, hdrTransfer.maxLuminance,
                    swapchain.hasHdrMetadata ? "" : " (default)");
            }
        }

        if (state.crossGpu && !fns.externalDmaBuf) {
            setError(state, "cross-GPU requested but VK_EXT_external_memory_dma_buf is unavailable");
            return false;
        }
        if (!fns.externalMemoryFd || !fns.externalSemaphoreFd) {
            setError(state, "external memory/semaphore FD is unavailable");
            return false;
        }

        const std::string deviceId = identifyPhysicalDevice(fns, activeConfig().gpu);
        const std::string generatorName = activeConfig().generator;
        const bool pullEligible = state.crossGpu &&
            !generatorName.starts_with("plugin:") &&
            pullCrossRequested();
        bool usePull = pullEligible && fns.getMemoryFd;
        if (pullEligible && !usePull) {
            logLine("%s pull cross-GPU transport unavailable; using push\n",
                TAG);
        }
        logLine("%s backend on %s, %s%s, %ux, %s%s\n", TAG,
            deviceId.c_str(),
            state.crossGpu ? "cross-GPU" : "same-GPU",
            usePull ? " (pull)" : "",
            state.multiplier, generatorName.c_str(),
            activeConfig().videoSafe ? ", video-safe" : "");
        if (const char* inpaint = std::getenv("OPENFG_INPAINT");
            inpaint && *inpaint && std::strcmp(inpaint, "0") != 0) {
            logLine("%s experimental inpainting enabled (OPENFG_INPAINT)\n",
                TAG);
        }
        if (openfg_layer::pacedPresentRequested()) {
            logLine("%s experimental paced presentation enabled "
                "(OPENFG_PACED_PRESENT)\n", TAG);
        }

        auto& generatorInstances = g_instances[fns.device];
        auto& instance = generatorInstances[generatorName];
        if (!instance) {
            const auto logCallback = [](const std::string& message) {
                logLine("%s %s\n", TAG, message.c_str());
            };
            if (generatorName.starts_with("plugin:")) {
                instance = openfg_layer::GeneratorInstance::createPlugin(
                    generatorName.substr(7),
                    deviceId,
                    std::string{},
                    state.crossGpu,
                    // Keep the built-in backend device alive for process exit
                    // as well; external plugins get the same flag in their
                    // create info.
                    true,
                    logCallback
                );
                logLine("%s external generator plugin '%s' loaded\n", TAG,
                    generatorName.substr(7).c_str());
            } else {
                instance = openfg_layer::GeneratorInstance::createBuiltin(
                    deviceId,
                    std::string{},
                    state.crossGpu,
                    true,
                    logCallback
                );
            }
        }
        state.instance = instance;
        openfg::PullFds pullFds{};
        VkImage sharedSource{};
        VkImage sharedDestination{};
        VkDeviceMemory sharedSourceMemory{};
        VkDeviceMemory sharedDestinationMemory{};
        if (usePull) {
            std::string exportError;
            bool exported = createExportedImage(fns, swapchain.extent,
                state.colorFormat, 2, VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                sharedSource, sharedSourceMemory, pullFds.sourceFd,
                exportError);
            if (exported) {
                exported = createExportedImage(fns, swapchain.extent,
                    state.colorFormat, openfg::kMaxInterpolatedFrames,
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                    sharedDestination, sharedDestinationMemory,
                    pullFds.destinationFd, exportError);
                if (!exported && sharedSource) {
                    fns.freeMemory(fns.device, sharedSourceMemory, nullptr);
                    fns.destroyImage(fns.device, sharedSource, nullptr);
                    sharedSource = VK_NULL_HANDLE;
                    sharedSourceMemory = VK_NULL_HANDLE;
                }
            }
            if (!exported) {
                logLine("%s pull cross-GPU transport setup failed (%s); "
                    "using push\n", TAG, exportError.c_str());
                usePull = false;
                if (pullFds.sourceFd >= 0) closeFd(pullFds.sourceFd);
                if (pullFds.destinationFd >= 0)
                    closeFd(pullFds.destinationFd);
                pullFds = {};
            }
        }
        try {
            state.context = std::make_unique<openfg_layer::GeneratorContext>(
                *instance,
                swapchain.extent.width,
                swapchain.extent.height,
                activeConfig().performanceMode,
                activeConfig().videoSafe,
                state.colorFormat,
                generatorName,
                hdrTransfer,
                pullFds
            );
        } catch (const std::exception& exception) {
            if (usePull) {
                if (sharedSource) {
                    fns.freeMemory(fns.device, sharedSourceMemory, nullptr);
                    fns.destroyImage(fns.device, sharedSource, nullptr);
                }
                if (sharedDestination) {
                    fns.freeMemory(fns.device, sharedDestinationMemory, nullptr);
                    fns.destroyImage(fns.device, sharedDestination, nullptr);
                }
                logLine("%s pull cross-GPU backend failed (%s); "
                    "using push\n", TAG, exception.what());
                usePull = false;
                sharedSource = VK_NULL_HANDLE;
                sharedSourceMemory = VK_NULL_HANDLE;
                sharedDestination = VK_NULL_HANDLE;
                sharedDestinationMemory = VK_NULL_HANDLE;
                try {
                    state.context = std::make_unique<
                        openfg_layer::GeneratorContext>(
                        *instance,
                        swapchain.extent.width,
                        swapchain.extent.height,
                        activeConfig().performanceMode,
                        activeConfig().videoSafe,
                        state.colorFormat,
                        generatorName,
                        hdrTransfer
                    );
                } catch (const std::exception& fallbackError) {
                    setError(state,
                        std::string("backend initialization failed: ") +
                        fallbackError.what());
                    return false;
                }
            } else {
                setError(state,
                    std::string("backend initialization failed: ") +
                    exception.what());
                return false;
            }
        }
        if (usePull) {
            state.source = sharedSource;
            state.sourceMemory = sharedSourceMemory;
            state.destination = sharedDestination;
            state.destinationMemory = sharedDestinationMemory;
            state.pullCross = true;
        }

        const auto fds = state.context->exportFds();
        if (usePull) {
            if (!importSyncSemaphore(state, fds.syncFd))
                return false;
        } else {
            if (!importImage(state, fds.sourceFd, 2, false)) {
                closeFd(fds.destinationFd);
                closeFd(fds.syncFd);
                return false;
            }
            if (!importImage(state, fds.destinationFd, openfg::kMaxInterpolatedFrames, true)) {
                closeFd(fds.syncFd);
                return false;
            }
            if (!importSyncSemaphore(state, fds.syncFd))
                return false;
        }

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = swapchain.queueFamily;
        if (fns.createCommandPool(fns.device, &poolInfo, nullptr, &state.pool) != VK_SUCCESS) {
            setError(state, "failed to create command pool");
            return false;
        }

        VkCommandBufferAllocateInfo cmdInfo{};
        cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cmdInfo.commandPool = state.pool;
        cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmdInfo.commandBufferCount = 1 + openfg::kMaxInterpolatedFrames;
        std::array<VkCommandBuffer, 1 + openfg::kMaxInterpolatedFrames> cmds{};
        if (fns.allocateCommandBuffers(fns.device, &cmdInfo, cmds.data()) != VK_SUCCESS) {
            setError(state, "failed to allocate command buffers");
            return false;
        }
        if (!fns.setLoaderData) {
            setError(state, "loader did not provide setDeviceLoaderData");
            return false;
        }
        for (VkCommandBuffer cmd : cmds) {
            if (!cmd || fns.setLoaderData(fns.device, cmd) != VK_SUCCESS) {
                setError(state, "failed to stamp command buffer dispatch");
                return false;
            }
        }
        state.sourceCmd = cmds[0];
        for (uint32_t i = 0; i < openfg::kMaxInterpolatedFrames; i++)
            state.destinationCmds[i] = cmds[i + 1];

        state.imageSync.resize(swapchain.images.size());
        for (ImageSync& sync : state.imageSync) {
            if (!createBinarySemaphore(fns, sync.sourceDone)) {
                setError(state, "failed to create semaphores");
                return false;
            }
            for (uint32_t i = 0; i < openfg::kMaxInterpolatedFrames; i++) {
                if (!createBinarySemaphore(fns, sync.acquire[i]) ||
                    !createBinarySemaphore(fns, sync.copyDone[i])) {
                    setError(state, "failed to create semaphores");
                    return false;
                }
            }
        }

        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (fns.createFence(fns.device, &fenceInfo, nullptr, &state.fence) != VK_SUCCESS) {
            setError(state, "failed to create fence");
            return false;
        }

        // Imported external-memory images must be created with an UNDEFINED
        // initial layout. Establish the GENERAL layout the copy/generate path
        // uses before the backend starts writing them.
        if (!queue || !fns.resetCommandBuffer || !fns.queueSubmit ||
            !fns.waitForFences || !fns.resetFences) {
            setError(state, "command submission unavailable for image setup");
            return false;
        }
        if (fns.resetCommandBuffer(state.sourceCmd, 0) != VK_SUCCESS) {
            setError(state, "failed to reset image setup command buffer");
            return false;
        }
        VkCommandBufferBeginInfo setupBegin{};
        setupBegin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        setupBegin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (fns.beginCommandBuffer(state.sourceCmd, &setupBegin) != VK_SUCCESS) {
            setError(state, "failed to begin image setup command buffer");
            return false;
        }
        imageBarrier(fns, state.sourceCmd, state.source,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
            0, 0, 0, 2);
        imageBarrier(fns, state.sourceCmd, state.destination,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
            0, 0, 0, openfg::kMaxInterpolatedFrames);
        if (fns.endCommandBuffer(state.sourceCmd) != VK_SUCCESS) {
            setError(state, "failed to end image setup command buffer");
            return false;
        }
        VkSubmitInfo setupSubmit{};
        setupSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        setupSubmit.commandBufferCount = 1;
        setupSubmit.pCommandBuffers = &state.sourceCmd;
        VkResult setupResult{};
        {
            openfg_layer::OptionalQueueLock queueLock;
            setupResult = fns.queueSubmit(queue, 1, &setupSubmit, state.fence);
        }
        if (setupResult != VK_SUCCESS) {
            setError(state, "failed to submit image setup");
            return false;
        }
        if (fns.waitForFences(fns.device, 1, &state.fence, VK_TRUE, UINT64_MAX) !=
            VK_SUCCESS) {
            setError(state, "failed waiting for image setup");
            return false;
        }
        if (fns.resetFences(fns.device, 1, &state.fence) != VK_SUCCESS) {
            setError(state, "failed to reset image setup fence");
            return false;
        }

        state.ready = true;
        return true;
    }

    void imageBarrier(
        const LayerDeviceFns& fns,
        VkCommandBuffer cmd,
        VkImage image,
        VkImageLayout oldLayout,
        VkImageLayout newLayout,
        VkAccessFlags srcAccess,
        VkAccessFlags dstAccess,
        uint32_t baseLayer,
        uint32_t layerCount
    ) {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = srcAccess;
        barrier.dstAccessMask = dstAccess;
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {
            VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, baseLayer, layerCount
        };
        fns.cmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
    }

    void recordCopy(
        const LayerDeviceFns& fns,
        VkCommandBuffer cmd,
        VkImage src,
        uint32_t srcLayer,
        VkImage dst,
        uint32_t dstLayer,
        VkExtent2D extent,
        bool sourceFromPresent,
        bool destinationToPresent,
        const openfg_layer::Overlay& overlay
    ) {
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        fns.beginCommandBuffer(cmd, &begin);

        if (sourceFromPresent) {
            imageBarrier(fns, cmd, src,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                0, VK_ACCESS_TRANSFER_READ_BIT, srcLayer, 1);
        } else {
            imageBarrier(fns, cmd, src,
                VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                0, VK_ACCESS_TRANSFER_READ_BIT, srcLayer, 1);
        }

        if (destinationToPresent) {
            imageBarrier(fns, cmd, dst,
                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0, VK_ACCESS_TRANSFER_WRITE_BIT, dstLayer, 1);
        } else {
            imageBarrier(fns, cmd, dst,
                VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                0, VK_ACCESS_TRANSFER_WRITE_BIT, dstLayer, 1);
        }

        VkImageBlit blit{};
        blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, srcLayer, 1 };
        blit.srcOffsets[0] = { 0, 0, 0 };
        blit.srcOffsets[1] = {
            static_cast<int32_t>(extent.width),
            static_cast<int32_t>(extent.height), 1
        };
        blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, dstLayer, 1 };
        blit.dstOffsets[0] = { 0, 0, 0 };
        blit.dstOffsets[1] = {
            static_cast<int32_t>(extent.width),
            static_cast<int32_t>(extent.height), 1
        };
        fns.cmdBlitImage(cmd,
            src, sourceFromPresent ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
            dst, destinationToPresent ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
            1, &blit, VK_FILTER_NEAREST);

        // Only now, so the text is never interpolated.
        if (sourceFromPresent && overlay.visible()) {
            imageBarrier(fns, cmd, src,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, srcLayer, 1);
            if (overlay.record(fns, cmd, src)) {
                imageBarrier(fns, cmd, src,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, srcLayer, 1);
            } else {
                imageBarrier(fns, cmd, src,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0, srcLayer, 1);
            }
        } else if (sourceFromPresent) {
            imageBarrier(fns, cmd, src,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_READ_BIT, 0, srcLayer, 1);
        }
        if (destinationToPresent) {
            if (overlay.visible()) {
                imageBarrier(fns, cmd, dst,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, dstLayer, 1);
                if (overlay.record(fns, cmd, dst)) {
                    imageBarrier(fns, cmd, dst,
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, dstLayer, 1);
                } else {
                    imageBarrier(fns, cmd, dst,
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0, dstLayer, 1);
                }
            } else {
                imageBarrier(fns, cmd, dst,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_TRANSFER_WRITE_BIT, 0, dstLayer, 1);
            }
        }

        fns.endCommandBuffer(cmd);
    }

}

namespace openfg_layer {

void logSession(FgState& state, bool force);

bool enabled() {
    return ::enabled();
}

bool debug() {
    openLog();
    return layerConfig().error.empty() && activeConfig().debug;
}

void drainDevicePacing(VkDevice device) {
    std::lock_guard lock(g_mutex);
    for (auto& [swapchain, state] : g_states) {
        (void)swapchain;
        if (state->device != device || !state->paced)
            continue;
        const VkResult result = state->paced->waitIdle();
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR &&
            activeConfig().debug) {
            logLine("%s paced present failed: %d\n", TAG,
                static_cast<int>(result));
        }
    }
}

unsigned multiplier() {
    return std::clamp(activeConfig().multiplier, 2u, 4u);
}

bool crossGpu() {
    return activeConfig().crossGpu;
}

bool presentTiming() {
    return activeConfig().presentTiming;
}

std::string extraSwapchainImages() {
    return activeConfig().extraSwapchainImages;
}

std::string presentMode() {
    return activeConfig().presentMode;
}

void addSwapchain(const LayerDeviceFns& fns, const SwapchainInfo& info) {
    SwapchainInfo stored = info;
    if (activeConfig().debug) {
        const char* mode = info.presentMode == VK_PRESENT_MODE_MAILBOX_KHR
            ? "MAILBOX"
            : info.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR
                ? "IMMEDIATE"
                : info.presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR
                    ? "FIFO_RELAXED"
                    : "FIFO/other";
        logLine("%s present mode: %s\n", TAG, mode);
    }
    if (info.extent.width && info.extent.height) {
        const auto display = queryDisplayRefresh(
            devicePciAddress(fns), info.extent.width, info.extent.height);
        if (display) {
            stored.displayRefresh = display->refreshHz;
            stored.displayConnector = display->connector;
            stored.vrrCapable = display->vrrCapable;
            stored.vrrEnabled = display->vrrEnabled;
            stored.displayCard = display->card;
            stored.displayConnectorId = display->connectorId;
            stored.displayCrtcId = display->crtcId;
            if (activeConfig().debug) {
                if (display->width && display->height) {
                    logLine("%s display: %s %ux%u @ %.2f Hz\n", TAG,
                        display->connector.c_str(), display->width,
                        display->height, display->refreshHz);
                } else {
                    logLine("%s display refresh: %.2f Hz (%s)\n", TAG,
                        display->refreshHz, display->connector.c_str());
                }
                if (display->vrrEnabled)
                    logLine("%s display VRR: enabled\n", TAG);
                else if (display->vrrCapable)
                    logLine("%s display VRR: capable, disabled\n", TAG);
            }
        } else if (activeConfig().maxPresentedFps < 0 ||
                   activeConfig().fillFps < 0.0) {
            static std::atomic<bool> warned{false};
            if (!warned.exchange(true)) {
                logLine("%s display refresh detection failed; "
                    "fill_fps/max_presented_fps = -1 cannot resolve the "
                    "display refresh\n", TAG);
            }
        }
    }
    std::lock_guard lock(g_mutex);
    g_swapchains[info.swapchain] = std::move(stored);
}

void setSwapchainHdrMetadata(
    VkSwapchainKHR swapchain,
    const VkHdrMetadataEXT& metadata
) {
    std::lock_guard lock(g_mutex);
    auto it = g_swapchains.find(swapchain);
    if (it == g_swapchains.end())
        return;
    it->second.hasHdrMetadata = true;
    it->second.minLuminance = metadata.minLuminance;
    it->second.maxLuminance = metadata.maxLuminance;
}

void removeSwapchain(VkDevice device, VkSwapchainKHR swapchain) {
    (void)device;
    std::lock_guard lock(g_mutex);
    auto it = g_states.find(swapchain);
    if (it != g_states.end()) {
        resetState(*it->second);
        g_states.erase(it);
    }
    g_swapchains.erase(swapchain);
}

void destroyDevice(VkDevice device) {
    std::lock_guard lock(g_mutex);
    for (auto it = g_states.begin(); it != g_states.end();) {
        if (it->second->device == device) {
            logSession(*it->second, true);
            resetState(*it->second);
            it = g_states.erase(it);
        } else {
            ++it;
        }
    }
    g_instances.erase(device);
    for (auto swapIt = g_swapchains.begin(); swapIt != g_swapchains.end();) {
        if (swapIt->second.device == device)
            swapIt = g_swapchains.erase(swapIt);
        else
            ++swapIt;
    }
    if (g_states.empty()) {
        stopBenchmark();
        clearStatus();
    }
}

std::atomic<uint64_t> g_presentIdCounter{0};

std::atomic<bool> g_timingQueueFallbackLogged{false};

VkResult presentNext(
    const LayerDeviceFns& fns,
    VkQueue queue,
    const VkPresentInfoKHR* info,
    PFN_vkQueuePresentKHR next,
    uint64_t* appPresentId = nullptr
) {
    if (appPresentId)
        *appPresentId = 0;
    const auto forward = [&](const VkPresentInfoKHR* presentInfo) {
        openfg_layer::OptionalQueueLock queueLock;
        return next(queue, presentInfo);
    };
    if (!info || info->swapchainCount == 0)
        return forward(info);

    bool appSuppliesPresentId{false};
    bool appSuppliesTiming{false};
    for (const auto* p = static_cast<const VkBaseInStructure*>(info->pNext);
         p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR ||
            p->sType == VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR) {
            appSuppliesPresentId = true;
        } else if (p->sType ==
            VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT) {
            appSuppliesTiming = true;
        }
    }

    const SwapchainInfo* swapInfo{};
    if (info->swapchainCount == 1 && info->pSwapchains &&
        (fns.presentTimingExt || fns.presentWait2)) {
        const auto it = g_swapchains.find(info->pSwapchains[0]);
        if (it != g_swapchains.end() &&
            (it->second.presentTiming || it->second.presentWait2)) {
            swapInfo = &it->second;
        }
    }
    if (swapInfo && (appSuppliesPresentId || appSuppliesTiming)) {
        // The application already owns one of our extension chains; leave it
        // alone and fall back to its own timing policy.
        return forward(info);
    }

    if (swapInfo && swapInfo->presentTiming) {
        const uint64_t id =
            g_presentIdCounter.fetch_add(1, std::memory_order_relaxed) + 1;
        VkPresentId2KHR idInfo{};
        idInfo.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR;
        idInfo.pNext = const_cast<void*>(info->pNext);
        idInfo.swapchainCount = 1;
        idInfo.pPresentIds = &id;

        VkPresentTimingInfoEXT timingInfo{};
        timingInfo.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT;
        timingInfo.timeDomainId = swapInfo->timingDomainId;
        timingInfo.presentStageQueries =
            appPresentId ? swapInfo->timingStages : 0;
        VkPresentTimingsInfoEXT timingsInfo{};
        timingsInfo.sType = VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT;
        timingsInfo.pNext = const_cast<void*>(info->pNext);
        timingsInfo.swapchainCount = 1;
        timingsInfo.pTimingInfos = &timingInfo;

        VkPresentInfoKHR copy = *info;
        if (appPresentId) {
            idInfo.pNext = &timingsInfo;
            copy.pNext = &idInfo;
        } else {
            copy.pNext = &idInfo;
        }

        VkResult result = forward(&copy);
        if (result == VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT) {
            if (!g_timingQueueFallbackLogged.exchange(true) &&
                activeConfig().debug) {
                logLine("%s present timing: results queue full; retrying "
                    "without timing query\n", TAG);
            }
            result = forward(info);
            if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
                return result;
            if (appPresentId)
                *appPresentId = 0;
            return result;
        }
        if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) &&
            appPresentId) {
            *appPresentId = id;
        }
        return result;
    }

    if (swapInfo && swapInfo->presentWait2 && fns.presentWait2 &&
        fns.waitForPresent2) {
        const uint64_t id =
            g_presentIdCounter.fetch_add(1, std::memory_order_relaxed) + 1;
        VkPresentId2KHR idInfo{};
        idInfo.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR;
        idInfo.pNext = const_cast<void*>(info->pNext);
        idInfo.swapchainCount = 1;
        idInfo.pPresentIds = &id;
        VkPresentInfoKHR copy = *info;
        copy.pNext = &idInfo;
        const VkResult result = forward(&copy);
        if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) &&
            appPresentId) {
            *appPresentId = id;
        }
        return result;
    }

    if (!fns.presentId || appSuppliesPresentId)
        return forward(info);

    uint64_t singleId{};
    std::vector<uint64_t> ids;
    uint64_t* idData{&singleId};
    if (info->swapchainCount > 1) {
        ids.resize(info->swapchainCount);
        idData = ids.data();
    }
    for (uint32_t i = 0; i < info->swapchainCount; i++)
        idData[i] = g_presentIdCounter.fetch_add(1, std::memory_order_relaxed) + 1;

    VkPresentIdKHR idInfo{};
    idInfo.sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR;
    idInfo.pNext = const_cast<void*>(info->pNext);
    idInfo.swapchainCount = info->swapchainCount;
    idInfo.pPresentIds = idData;

    VkPresentInfoKHR copy = *info;
    copy.pNext = &idInfo;
    if (appPresentId)
        *appPresentId = idData[0];
    return forward(&copy);
}

uint64_t steadyNs(std::chrono::steady_clock::time_point point) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            point.time_since_epoch()).count());
}

bool convertPresentStageTime(
    const FgState& state,
    const LayerDeviceFns& fns,
    VkTimeDomainKHR domain,
    uint64_t domainId,
    VkPresentStageFlagsEXT stage,
    uint64_t raw,
    uint64_t* outNs
) {
    if (!raw || !outNs)
        return false;
    if (domain == VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR ||
        domain == VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT) {
        *outNs = raw;
        return true;
    }
    if (!fns.getCalibratedTimestamps ||
        (domain != VK_TIME_DOMAIN_SWAPCHAIN_LOCAL_EXT &&
         domain != VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT)) {
        return false;
    }
    VkSwapchainCalibratedTimestampInfoEXT swapchainInfo{};
    swapchainInfo.sType =
        VK_STRUCTURE_TYPE_SWAPCHAIN_CALIBRATED_TIMESTAMP_INFO_EXT;
    swapchainInfo.swapchain = state.swapchain;
    swapchainInfo.presentStage =
        domain == VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT ? stage : 0;
    swapchainInfo.timeDomainId = domainId;
    VkCalibratedTimestampInfoKHR infos[2]{};
    infos[0].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
    infos[0].timeDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
    infos[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
    infos[1].pNext = &swapchainInfo;
    infos[1].timeDomain = domain;
    uint64_t timestamps[2]{};
    uint64_t maxDeviation{};
    if (fns.getCalibratedTimestamps(fns.device, 2, infos, timestamps,
            &maxDeviation) != VK_SUCCESS || timestamps[0] == 0 ||
        timestamps[1] == 0) {
        return false;
    }
    const int64_t offset =
        static_cast<int64_t>(timestamps[0]) - static_cast<int64_t>(timestamps[1]);
    *outNs = static_cast<uint64_t>(static_cast<int64_t>(raw) + offset);
    return true;
}

void pollPresentLatency(FgState& state, const LayerDeviceFns& fns) {
    const auto swapIt = g_swapchains.find(state.swapchain);
    const SwapchainInfo* swapInfo =
        swapIt != g_swapchains.end() ? &swapIt->second : nullptr;
    const bool presentTiming = fns.presentTimingExt && swapInfo &&
        swapInfo->presentTiming;
    if (presentTiming && fns.getPastPresentationTiming) {
        if (fns.getSwapchainTimingProperties) {
            VkSwapchainTimingPropertiesEXT properties{};
            properties.sType =
                VK_STRUCTURE_TYPE_SWAPCHAIN_TIMING_PROPERTIES_EXT;
            uint64_t counter{};
            if (fns.getSwapchainTimingProperties(fns.device, state.swapchain,
                    &properties, &counter) == VK_SUCCESS &&
                (counter != state.adaptive.timingPropsCounter ||
                 properties.refreshDuration !=
                     state.adaptive.timingRefreshDuration ||
                 properties.refreshInterval !=
                     state.adaptive.timingRefreshInterval)) {
                state.adaptive.timingPropsCounter = counter;
                state.adaptive.timingRefreshDuration =
                    properties.refreshDuration;
                state.adaptive.timingRefreshInterval =
                    properties.refreshInterval;
                if (properties.refreshDuration > 0) {
                    const double refreshMs =
                        static_cast<double>(properties.refreshDuration) / 1e6;
                    const double intervalMs =
                        static_cast<double>(properties.refreshInterval) / 1e6;
                    const char* mode =
                        properties.refreshInterval == 0 ? "VRR unknown" :
                        properties.refreshInterval == UINT64_MAX ? "VRR" :
                        (properties.refreshInterval ==
                                properties.refreshDuration ? "FRR" : "variable");
                    logLine("%s present timing: refresh %.3f ms, "
                        "interval %.3f ms (%s, refresh %.2f Hz)\n",
                        TAG, refreshMs, intervalMs, mode,
                        refreshMs > 0.0 ? 1000.0 / refreshMs : 0.0);
                }
            }
        }

        if (!state.adaptive.pendingPresents.empty() &&
            fns.getPastPresentationTiming) {
            constexpr uint32_t kMaxResults = 32;
            constexpr uint32_t kMaxStages = 4;
            std::array<VkPresentStageTimeEXT, kMaxResults * kMaxStages>
                stageTimes{};
            std::array<VkPastPresentationTimingEXT, kMaxResults> timings{};
            for (uint32_t i = 0; i < kMaxResults; i++) {
                timings[i].sType =
                    VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_EXT;
                timings[i].presentStageCount = kMaxStages;
                timings[i].pPresentStages = &stageTimes[i * kMaxStages];
            }
            VkPastPresentationTimingInfoEXT query{};
            query.sType =
                VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_INFO_EXT;
            query.swapchain = state.swapchain;
            VkPastPresentationTimingPropertiesEXT resultProperties{};
            resultProperties.sType =
                VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_PROPERTIES_EXT;
            resultProperties.presentationTimingCount = kMaxResults;
            resultProperties.pPresentationTimings = timings.data();
            const VkResult queryResult = fns.getPastPresentationTiming(
                fns.device, &query, &resultProperties);
            if (queryResult != VK_SUCCESS && queryResult != VK_INCOMPLETE) {
                if (!state.adaptive.timingErrorLogged) {
                    state.adaptive.timingErrorLogged = true;
                    logLine("%s present timing: query failed (%d)\n", TAG,
                        static_cast<int>(queryResult));
                }
            } else {
                for (uint32_t i = 0;
                     i < resultProperties.presentationTimingCount; i++) {
                    const auto& entry = timings[i];
                    if (entry.presentId == 0)
                        continue;
                    auto pendingIt = std::find_if(
                        state.adaptive.pendingPresents.begin(),
                        state.adaptive.pendingPresents.end(),
                        [&](const auto& item) {
                            return item.first == entry.presentId;
                        });
                    if (pendingIt == state.adaptive.pendingPresents.end())
                        continue;
                    if (!entry.reportComplete)
                        continue;
                    const uint64_t submitted = steadyNs(pendingIt->second);
                    uint64_t queueEnd{};
                    uint64_t dequeued{};
                    uint64_t firstPixelOut{};
                    uint64_t firstPixelVisible{};
                    for (uint32_t sIdx = 0;
                         sIdx < entry.presentStageCount && sIdx < kMaxStages;
                         sIdx++) {
                        const auto& stage = entry.pPresentStages[sIdx];
                        if (!stage.time)
                            continue;
                        switch (stage.stage) {
                            case VK_PRESENT_STAGE_QUEUE_OPERATIONS_END_BIT_EXT:
                                queueEnd = stage.time;
                                break;
                            case VK_PRESENT_STAGE_REQUEST_DEQUEUED_BIT_EXT:
                                dequeued = stage.time;
                                break;
                            case VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT:
                                firstPixelOut = stage.time;
                                break;
                            case VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT:
                                firstPixelVisible = stage.time;
                                break;
                            default:
                                break;
                        }
                    }
                    struct StageCandidate {
                        VkPresentStageFlagsEXT stage;
                        uint64_t raw;
                    };
                    const std::array<StageCandidate, 4> candidates{{
                        { VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT,
                            firstPixelVisible },
                        { VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT,
                            firstPixelOut },
                        { VK_PRESENT_STAGE_REQUEST_DEQUEUED_BIT_EXT, dequeued },
                        { VK_PRESENT_STAGE_QUEUE_OPERATIONS_END_BIT_EXT,
                            queueEnd }
                    }};
                    std::array<bool, 4> valid{};
                    std::array<uint64_t, 4> monotonicTimes{};
                    for (size_t c = 0; c < candidates.size(); c++) {
                        const auto& candidate = candidates[c];
                        if (!candidate.raw)
                            continue;
                        uint64_t monotonic{};
                        if (!convertPresentStageTime(state, fns,
                                entry.timeDomain, entry.timeDomainId,
                                candidate.stage, candidate.raw, &monotonic)) {
                            continue;
                        }
                        if (monotonic < submitted ||
                            monotonic - submitted >= 10ULL * 1000 * 1000 * 1000) {
                            continue;
                        }
                        valid[c] = true;
                        monotonicTimes[c] = monotonic;
                    }
                    bool recorded = false;
                    VkPresentStageFlagsEXT chosenStage{};
                    uint64_t chosenRaw{};
                    double chosenLatencyMs{};
                    for (size_t c = 0; c < candidates.size(); c++) {
                        if (!valid[c])
                            continue;
                        // A later stage cannot complete before an earlier
                        // stage that reported a valid timestamp.
                        bool ordered = true;
                        for (size_t later = c + 1; later < candidates.size();
                             later++) {
                            if (valid[later] &&
                                monotonicTimes[later] > monotonicTimes[c]) {
                                ordered = false;
                                break;
                            }
                        }
                        if (!ordered)
                            continue;
                        chosenStage = candidates[c].stage;
                        chosenRaw = candidates[c].raw;
                        chosenLatencyMs =
                            (static_cast<double>(monotonicTimes[c]) -
                             static_cast<double>(submitted)) / 1e6;
                        recorded = true;
                        break;
                    }
                    if (!state.adaptive.timingStageLogged && chosenRaw) {
                        state.adaptive.timingStageLogged = true;
                        logLine("%s present timing sample: id=%llu "
                            "domain=%d#%llu stage=0x%x raw=%llu "
                            "queue_end=%llu dequeued=%llu pixel_out=%llu "
                            "visible=%llu latency=%.3f ms\n", TAG,
                            static_cast<unsigned long long>(entry.presentId),
                            static_cast<int>(entry.timeDomain),
                            static_cast<unsigned long long>(entry.timeDomainId),
                            static_cast<unsigned>(chosenStage),
                            static_cast<unsigned long long>(chosenRaw),
                            static_cast<unsigned long long>(queueEnd),
                            static_cast<unsigned long long>(dequeued),
                            static_cast<unsigned long long>(firstPixelOut),
                            static_cast<unsigned long long>(firstPixelVisible),
                            chosenLatencyMs);
                    }
                    if (recorded) {
                        state.adaptive.presentLatencies.push_back(chosenLatencyMs);
                        if (g_benchmark.recorder)
                            g_benchmark.recorder->observePresentLatency(
                                chosenLatencyMs);
                    }
                    state.adaptive.pendingPresents.erase(pendingIt);
                }
            }
        }
        while (state.adaptive.pendingPresents.size() > 64)
            state.adaptive.pendingPresents.pop_front();
        return;
    }

    if (swapInfo && swapInfo->presentWait2 && fns.presentWait2 &&
        fns.waitForPresent2) {
        const auto now = std::chrono::steady_clock::now();
        while (!state.adaptive.pendingPresents.empty()) {
            const auto [id, submitted] = state.adaptive.pendingPresents.front();
            VkPresentWait2InfoKHR waitInfo{};
            waitInfo.sType = VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR;
            waitInfo.presentId = id;
            waitInfo.timeout = 0;
            const VkResult result =
                fns.waitForPresent2(fns.device, state.swapchain, &waitInfo);
            if (result == VK_TIMEOUT)
                break;
            if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
                const double latencyMs =
                    std::chrono::duration<double, std::milli>(
                        now - submitted).count();
                state.adaptive.presentLatencies.push_back(latencyMs);
                if (g_benchmark.recorder)
                    g_benchmark.recorder->observePresentLatency(latencyMs);
            }
            state.adaptive.pendingPresents.pop_front();
        }
        while (state.adaptive.pendingPresents.size() > 8)
            state.adaptive.pendingPresents.pop_front();
        return;
    }

    if (!fns.presentId || !fns.waitForPresent || state.failed)
        return;
    const auto now = std::chrono::steady_clock::now();
    while (!state.adaptive.pendingPresents.empty()) {
        const auto [id, submitted] = state.adaptive.pendingPresents.front();
        const VkResult result =
            fns.waitForPresent(fns.device, state.swapchain, id, 0);
        if (result == VK_TIMEOUT)
            break;
        if (result == VK_SUCCESS) {
            const double latencyMs =
                std::chrono::duration<double, std::milli>(now - submitted).count();
            state.adaptive.presentLatencies.push_back(latencyMs);
            if (g_benchmark.recorder)
                g_benchmark.recorder->observePresentLatency(latencyMs);
        }
        state.adaptive.pendingPresents.pop_front();
    }
    while (state.adaptive.pendingPresents.size() > 8)
        state.adaptive.pendingPresents.pop_front();
}

bool ensureOverlayPath(
    FgState& state,
    const LayerDeviceFns& fns,
    uint32_t queueFamily,
    size_t imageCount
) {
    if (!state.overlayCmd) {
        if (!fns.createCommandPool || !fns.allocateCommandBuffers ||
            !fns.beginCommandBuffer || !fns.endCommandBuffer ||
            !fns.queueSubmit || !fns.createFence ||
            !fns.waitForFences || !fns.resetFences ||
            !fns.setLoaderData)
            return false;
        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = queueFamily;
        if (fns.createCommandPool(fns.device, &poolInfo, nullptr,
                &state.overlayPool) != VK_SUCCESS)
            return false;
        VkCommandBufferAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        alloc.commandPool = state.overlayPool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        if (fns.allocateCommandBuffers(fns.device, &alloc,
                &state.overlayCmd) != VK_SUCCESS ||
            !state.overlayCmd ||
            fns.setLoaderData(fns.device, state.overlayCmd) != VK_SUCCESS) {
            fns.destroyCommandPool(fns.device, state.overlayPool, nullptr);
            state.overlayPool = {};
            state.overlayCmd = {};
            return false;
        }
    }
    if (state.overlayDone.size() < imageCount)
        state.overlayDone.resize(imageCount, VkSemaphore{});
    for (size_t i = 0; i < imageCount; i++) {
        if (!state.overlayDone[i] && !createBinarySemaphore(fns, state.overlayDone[i]))
            return false;
    }
    if (!state.overlayFence) {
        VkFenceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        if (fns.createFence(fns.device, &info, nullptr,
                &state.overlayFence) != VK_SUCCESS)
            return false;
    }
    return true;
}

VkResult presentOverlayOnly(
    FgState& state,
    const LayerDeviceFns& fns,
    VkQueue queue,
    const VkPresentInfoKHR* presentInfo,
    PFN_vkQueuePresentKHR nextPresent,
    const SwapchainInfo& swapInfo,
    uint32_t queueFamily,
    const openfg::config::Config& config,
    const LiveSettings& live
) {
    const uint32_t appImage = presentInfo->pImageIndices[0];
    if (appImage >= swapInfo.images.size())
        return presentNext(fns, queue, presentInfo, nextPresent);
    if (!state.queueGraphics)
        return presentNext(fns, queue, presentInfo, nextPresent);

    // The overlay-only path does not start the generator, so wait for any
    // prior copy/overlay submission before touching the mapped text buffer or
    // resetting the single overlay command buffer. Without this the text
    // disappears/flashes while generation is idle.
    if (!waitPendingFence(fns, state.fence, state.fencePending) ||
        !waitPendingFence(fns, state.overlayFence, state.overlayFencePending))
        return presentNext(fns, queue, presentInfo, nextPresent);

    state.overlay.frame(fns, 0, swapInfo.format, swapInfo.extent,
        swapInfo.images,
        overlayInfo(config, live, state.adaptive.generating, 0.0,
            state.vrrCapable, state.vrrEnabled, state.queueGraphics),
        live.overlayOptions);
    if (!state.overlay.visible() || !fns.resetCommandBuffer)
        return presentNext(fns, queue, presentInfo, nextPresent);
    if (!ensureOverlayPath(state, fns, queueFamily, swapInfo.images.size()) ||
        !fns.cmdPipelineBarrier)
        return presentNext(fns, queue, presentInfo, nextPresent);

    VkCommandBuffer cmd = state.overlayCmd;
    fns.resetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (fns.beginCommandBuffer(cmd, &begin) != VK_SUCCESS)
        return presentNext(fns, queue, presentInfo, nextPresent);

    const VkImage image = swapInfo.images[appImage];
    imageBarrier(fns, cmd, image,
        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        0, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, 1);
    if (!state.overlay.record(fns, cmd, image)) {
        imageBarrier(fns, cmd, image,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0, 0, 1);
        fns.endCommandBuffer(cmd);
        return presentNext(fns, queue, presentInfo, nextPresent);
    }
    imageBarrier(fns, cmd, image,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, 0, 1);
    fns.endCommandBuffer(cmd);

    std::vector<VkPipelineStageFlags> waitStages(
        presentInfo->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSemaphore done = state.overlayDone[appImage];
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = presentInfo->waitSemaphoreCount;
    submit.pWaitSemaphores = presentInfo->pWaitSemaphores;
    submit.pWaitDstStageMask = waitStages.data();
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &done;
    VkResult overlaySubmitResult{};
    {
        openfg_layer::OptionalQueueLock queueLock;
        overlaySubmitResult = fns.queueSubmit(
            queue, 1, &submit, state.overlayFence);
    }
    if (overlaySubmitResult != VK_SUCCESS)
        return presentNext(fns, queue, presentInfo, nextPresent);
    state.overlayFencePending = true;

    VkPresentInfoKHR overlaid = *presentInfo;
    overlaid.waitSemaphoreCount = 1;
    overlaid.pWaitSemaphores = &done;
    uint64_t appPresentId{};
    const VkResult result = presentNext(
        fns, queue, &overlaid, nextPresent, &appPresentId);
    if (appPresentId)
        state.adaptive.pendingPresents.emplace_back(
            appPresentId, std::chrono::steady_clock::now());
    return result;
}

void logSession(FgState& state, bool force) {
    if (!activeConfig().debug)
        return;
    auto& adaptive = state.adaptive;
    if (adaptive.sessionStart == std::chrono::steady_clock::time_point{})
        return;
    const auto now = std::chrono::steady_clock::now();
    if (!force && adaptive.lastSessionReport != std::chrono::steady_clock::time_point{} &&
        now - adaptive.lastSessionReport < std::chrono::seconds(30))
        return;

    const double elapsed =
        std::chrono::duration<double>(now - adaptive.sessionStart).count();
    if (elapsed <= 0.0)
        return;
    const uint64_t presented = adaptive.sessionPresents + adaptive.sessionGenerated;
    const double appFps = static_cast<double>(adaptive.sessionPresents) / elapsed;
    const double presentedFps = static_cast<double>(presented) / elapsed;
    const double generatedPct = presented > 0
        ? 100.0 * static_cast<double>(adaptive.sessionGenerated) /
            static_cast<double>(presented)
        : 0.0;
    const double modeTotalMs =
        adaptive.sessionGeneratingMs + adaptive.sessionNativeMs;
    const double generatingPct = modeTotalMs > 0.0
        ? 100.0 * adaptive.sessionGeneratingMs / modeTotalMs
        : 0.0;
    const double overhead = adaptive.sessionOverheadSamples > 0
        ? adaptive.sessionOverheadSum /
            static_cast<double>(adaptive.sessionOverheadSamples)
        : 0.0;

    logLine("%s session: %.1f s, app %.1f fps, presented %.1f fps, "
        "generated %.0f%%, gen time %.0f%%, overhead avg %.2f ms, "
        "present p50 %.2f / p95 %.2f / p99 %.2f ms, "
        "frame p50 %.2f / p95 %.2f ms\n",
        TAG, elapsed, appFps, presentedFps, generatedPct, generatingPct,
        overhead,
        histogramPercentile(adaptive.sessionLatencyBins,
            adaptive.sessionLatencySamples, 0.50),
        histogramPercentile(adaptive.sessionLatencyBins,
            adaptive.sessionLatencySamples, 0.95),
        histogramPercentile(adaptive.sessionLatencyBins,
            adaptive.sessionLatencySamples, 0.99),
        histogramPercentile(adaptive.sessionFrameBins,
            adaptive.sessionFrameSamples, 0.50),
        histogramPercentile(adaptive.sessionFrameBins,
            adaptive.sessionFrameSamples, 0.95));
    adaptive.lastSessionReport = now;
}

void reportPerf(FgState& state) {
    if (!activeConfig().debug)
        return;
    auto& adaptive = state.adaptive;
    const auto now = std::chrono::steady_clock::now();
    if (adaptive.reportTime == std::chrono::steady_clock::time_point{}) {
        adaptive.reportTime = now;
        adaptive.sessionStart = now;
        adaptive.lastSessionReport = now;
        return;
    }
    const double elapsed =
        std::chrono::duration<double>(now - adaptive.reportTime).count();
    if (elapsed < 5.0)
        return;

    adaptive.sessionPresents += adaptive.reportPresents;
    adaptive.sessionGenerated += adaptive.reportGenerated;
    adaptive.sessionGeneratingMs += adaptive.reportGeneratingMs;
    adaptive.sessionNativeMs += adaptive.reportNativeMs;
    adaptive.sessionOverheadSum += adaptive.reportOverheadSum;
    adaptive.sessionOverheadSamples += adaptive.reportOverheadSamples;
    for (const double ms : adaptive.presentLatencies) {
        adaptive.sessionLatencyBins[latencyBin(ms)]++;
        adaptive.sessionLatencySamples++;
    }
    for (const double ms : adaptive.frameIntervals) {
        adaptive.sessionFrameBins[latencyBin(ms)]++;
        adaptive.sessionFrameSamples++;
    }

    const uint64_t presented =
        adaptive.reportPresents + adaptive.reportGenerated;
    const double appFps =
        static_cast<double>(adaptive.reportPresents) / elapsed;
    const double presentedFps = static_cast<double>(presented) / elapsed;
    const double generatedPct = presented > 0
        ? 100.0 * static_cast<double>(adaptive.reportGenerated) /
            static_cast<double>(presented)
        : 0.0;
    const double modeTotalMs =
        adaptive.reportGeneratingMs + adaptive.reportNativeMs;
    const double generatingPct = modeTotalMs > 0.0
        ? 100.0 * adaptive.reportGeneratingMs / modeTotalMs
        : 0.0;
    const double overhead = adaptive.reportOverheadSamples > 0
        ? adaptive.reportOverheadSum /
            static_cast<double>(adaptive.reportOverheadSamples)
        : 0.0;

    logLine("%s perf: app %.1f fps, presented %.1f fps, generated %.0f%%, "
        "gen time %.0f%%, overhead avg %.2f ms, frame p50 %.2f ms, "
        "p95 %.2f ms, generating %s\n",
        TAG, appFps, presentedFps, generatedPct, generatingPct, overhead,
        samplePercentile(adaptive.frameIntervals, 0.50),
        samplePercentile(adaptive.frameIntervals, 0.95),
        adaptive.generating ? "yes" : "no");
    if (adaptive.reportPathSamples > 0) {
        const double count = static_cast<double>(adaptive.reportPathSamples);
        logLine("%s path: source %.2f ms, generate %.2f ms, copies %.2f ms, "
            "present %.2f ms (%llu frames)\n", TAG,
            adaptive.reportSourceMs / count,
            adaptive.reportGenerateMs / count,
            adaptive.reportCopyMs / count,
            adaptive.reportPresentMs / count,
            static_cast<unsigned long long>(adaptive.reportPathSamples));
    }
    if (!adaptive.presentLatencies.empty()) {
        logLine("%s present latency: p50 %.2f ms, p95 %.2f ms, p99 %.2f ms "
            "(%zu samples)\n", TAG,
            samplePercentile(adaptive.presentLatencies, 0.50),
            samplePercentile(adaptive.presentLatencies, 0.95),
            samplePercentile(adaptive.presentLatencies, 0.99),
            adaptive.presentLatencies.size());
    }
    logSession(state, false);

    adaptive.reportTime = now;
    adaptive.reportPresents = 0;
    adaptive.reportGenerated = 0;
    adaptive.reportGeneratingMs = 0.0;
    adaptive.reportNativeMs = 0.0;
    adaptive.reportOverheadSum = 0.0;
    adaptive.reportOverheadSamples = 0;
    adaptive.reportSourceMs = 0.0;
    adaptive.reportGenerateMs = 0.0;
    adaptive.reportCopyMs = 0.0;
    adaptive.reportPresentMs = 0.0;
    adaptive.reportPathSamples = 0;
    adaptive.presentLatencies.clear();
    adaptive.frameIntervals.clear();
}

VkResult present(
    const LayerDeviceFns& fns,
    VkQueue queue,
    uint32_t queueFamily,
    const VkPresentInfoKHR* presentInfo,
    PFN_vkQueuePresentKHR nextPresent
) {
    if (!presentInfo || presentInfo->swapchainCount != 1 ||
        !presentInfo->pSwapchains || !presentInfo->pImageIndices)
        return presentNext(fns, queue, presentInfo, nextPresent);

    std::lock_guard lock(g_mutex);

    const VkSwapchainKHR swapchain = presentInfo->pSwapchains[0];
    const auto swapIt = g_swapchains.find(swapchain);
    if (swapIt == g_swapchains.end())
        return presentNext(fns, queue, presentInfo, nextPresent);
    const SwapchainInfo& swapInfo = swapIt->second;

    if (swapInfo.queueFamily != queueFamily || swapInfo.images.empty())
        return presentNext(fns, queue, presentInfo, nextPresent);

    const LiveSettings live = liveSettings();
    const bool active = activeNow(live);
    auto stateIt = g_states.find(swapchain);
    if (!active) {
        if (stateIt != g_states.end() && stateIt->second->wasActive) {
            stopBenchmark();
            resetState(*stateIt->second);
            stateIt->second->wasActive = false;
            clearStatus();
            if (activeConfig().debug)
                logLine("%s detached: pid %d, presenting passthrough\n",
                    TAG, static_cast<int>(getpid()));
        }
        return presentNext(fns, queue, presentInfo, nextPresent);
    }

    FgState* state{};
    if (stateIt == g_states.end()) {
        auto newState = std::make_unique<FgState>();
        state = newState.get();
        g_states[swapchain] = std::move(newState);
    } else {
        state = stateIt->second.get();
    }
    state->wasActive = true;

    if (state->paced) {
        const VkResult pacedResult = state->paced->waitIdle();
        if (pacedResult != VK_SUCCESS && pacedResult != VK_SUBOPTIMAL_KHR &&
            activeConfig().debug) {
            logLine("%s paced present failed: %d\n", TAG,
                static_cast<int>(pacedResult));
        }
    }

    state->device = fns.device;
    state->fns = &fns;
    state->swapchain = swapchain;
    state->displayRefresh = swapInfo.displayRefresh;
    state->vrrCapable = swapInfo.vrrCapable;
    state->vrrEnabled = swapInfo.vrrEnabled;
    state->displayCard = swapInfo.displayCard;
    state->displayConnectorId = swapInfo.displayConnectorId;
    state->displayCrtcId = swapInfo.displayCrtcId;
    configureOverlayQueue(*state, fns, queueFamily);
    const auto& config = activeConfig();
    syncBenchmark(swapInfo, config, live);
    if (!g_sessionLogged) {
        g_sessionLogged = true;
        std::string cap = "off";
        if (live.maxPresentedFps < 0)
            cap = "auto";
        else if (live.maxPresentedFps > 0)
            cap = std::to_string(live.maxPresentedFps) + " fps";
        logLine("%s session: pid %d, %ux %s, max presented %s, display %s @ %.2f Hz\n",
            TAG, static_cast<int>(getpid()),
            live.multiplier, config.generator.c_str(),
            cap.c_str(),
            swapInfo.displayConnector.empty() ? "unknown"
                                              : swapInfo.displayConnector.c_str(),
            swapInfo.displayRefresh);
    }
    if (config.presentTiming && !state->timingLogged) {
        state->timingLogged = true;
        logLine("%s present timing: ext=%d legacy=%d wait2=%d "
            "(id=%d wait=%p)\n", TAG,
            static_cast<int>(fns.presentTimingExt),
            static_cast<int>(fns.presentId),
            static_cast<int>(fns.presentWait2),
            static_cast<int>(fns.presentId),
            reinterpret_cast<void*>(fns.waitForPresent));
    }
    pollPresentLatency(*state, fns);

    if (state->failed)
        return presentNext(fns, queue, presentInfo, nextPresent);

    reportPerf(*state);
    state->adaptive.reportPresents++;

    const auto layerStart = std::chrono::steady_clock::now();
    BenchmarkFrameScope bench{state, &live, {}, layerStart};

    // Apply live setting changes from the runtime control file.
    if (state->appliedLive) {
        if (state->appliedMultiplier != live.multiplier) {
            state->adaptive.resetPending = true;
            resetFill(state->adaptive);
            if (config.debug)
                logLine("%s control: multiplier %u -> %u\n", TAG,
                    state->appliedMultiplier, live.multiplier);
        }
        if (state->appliedFillFps != live.fillFps)
            resetFill(state->adaptive);
        if (state->appliedTargetFps != live.targetFps ||
            state->appliedMaxPresentedFps != live.maxPresentedFps) {
            state->adaptive.aboveSince = {};
            state->adaptive.belowSince = {};
            resetFill(state->adaptive);
        }
    }
    state->appliedLive = true;
    state->appliedMultiplier = live.multiplier;
    state->appliedFillFps = live.fillFps;
    state->appliedTargetFps = live.targetFps;
    state->appliedMaxPresentedFps = live.maxPresentedFps;
    state->multiplier = live.multiplier;

    const bool generate = shouldGenerate(*state, config, live);
    state->adaptive.statusPresents++;

    if (!generate && !live.overlay) {
        state->adaptive.overheadMs = 0.0;
        maybeWriteStatus(*state, config, live);
        state->overlay.frame(fns, 0, swapInfo.format, swapInfo.extent,
            swapInfo.images,
            overlayInfo(config, live, false, 0.0,
                state->vrrCapable, state->vrrEnabled,
                state->queueGraphics),
            live.overlayOptions);
        uint64_t appPresentId{};
        const VkResult result = presentNext(
            fns, queue, presentInfo, nextPresent, &appPresentId);
        if (appPresentId)
            state->adaptive.pendingPresents.emplace_back(appPresentId, layerStart);
        return result;
    }

    if (!generate) {
        state->adaptive.overheadMs = 0.0;
        maybeWriteStatus(*state, config, live);
        return presentOverlayOnly(*state, fns, queue, presentInfo,
            nextPresent, swapInfo, swapInfo.queueFamily, config, live);
    }

    if (state->adaptive.resetPending) {
        resetState(*state);
        state->device = fns.device;
        state->fns = &fns;
        state->swapchain = swapchain;
        state->displayRefresh = swapInfo.displayRefresh;
        state->vrrCapable = swapInfo.vrrCapable;
        state->vrrEnabled = swapInfo.vrrEnabled;
        state->displayCard = swapInfo.displayCard;
        state->displayConnectorId = swapInfo.displayConnectorId;
        state->displayCrtcId = swapInfo.displayCrtcId;
        state->vrrRefresh = {};
        configureOverlayQueue(*state, fns, queueFamily);
        state->adaptive.resetPending = false;
        state->appliedLive = true;
        state->appliedMultiplier = live.multiplier;
        state->appliedFillFps = live.fillFps;
        state->appliedTargetFps = live.targetFps;
        state->appliedMaxPresentedFps = live.maxPresentedFps;
        state->multiplier = live.multiplier;
    }

    if (!state->ready) {
        bool initialized{false};
        const auto initStart = std::chrono::steady_clock::now();
        try {
            initialized = initializeState(*state, fns, swapInfo, live, queue);
        } catch (const std::exception& exception) {
            setError(*state, std::string("backend initialization failed: ") + exception.what());
        }
        if (initialized && config.debug) {
            logLine("%s backend init: %.1f ms\n", TAG,
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - initStart).count());
        }
        if (!initialized) {
            clearStatus();
            return presentNext(fns, queue, presentInfo, nextPresent);
        }
    }
    maybeWriteStatus(*state, config, live);

    const uint32_t mostFrames = std::min(
        state->multiplier - 1, openfg::kMaxInterpolatedFrames);
    if (!live.latencyGovernor)
        state->adaptive.governor.reset();
    if (state->fencePending) {
        const bool fenceReady = !fns.getFenceStatus ||
            fns.getFenceStatus(fns.device, state->fence) != VK_NOT_READY;
        if (live.latencyGovernor &&
            (state->adaptive.lastGenerated > 0 || fenceReady)) {
            const bool changed = state->adaptive.governor.observe(
                !fenceReady, mostFrames);
            if (changed && config.debug) {
                logLine("%s governor: level %u, max generated %u%s\n", TAG,
                    state->adaptive.governor.level(),
                    state->adaptive.governor.limit(mostFrames),
                    fenceReady ? "" : " (late fence)");
            }
        }
        // Real frames come first: while the GPU is still on the last frame's
        // work, this one is shown as it is, and the next generates nothing,
        // since it would interpolate across a frame the layer never saw.
        // The overlay is drawn in the copy path below, so keep waiting while
        // it is visible; otherwise skipped frames would make it flash.
        if (!live.overlay && !fenceReady) {
            const auto plan = openfg_layer::resolvePacing(
                state->displayRefresh, live.fillFps, live.maxPresentedFps,
                live.multiplier, live.targetFps, live.capped);
            if (plan.fillTargetFps <= 0.0)
                resetFill(state->adaptive);
            state->afterSkip = true;
            uint64_t appPresentId{};
            const VkResult result = presentNext(
                fns, queue, presentInfo, nextPresent, &appPresentId);
            if (appPresentId)
                state->adaptive.pendingPresents.emplace_back(appPresentId, layerStart);
            return result;
        }
        if (fns.waitForFences(fns.device, 1, &state->fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
            return presentNext(fns, queue, presentInfo, nextPresent);
        fns.resetFences(fns.device, 1, &state->fence);
        state->fencePending = false;
    }
    if (!waitPendingFence(fns, state->overlayFence,
            state->overlayFencePending))
        return presentNext(fns, queue, presentInfo, nextPresent);

    const uint32_t allowedFrames = live.latencyGovernor
        ? state->adaptive.governor.limit(mostFrames) : mostFrames;
    const openfg_layer::PacingPlan pacing = openfg_layer::resolvePacing(
        state->displayRefresh, live.fillFps, live.maxPresentedFps,
        live.multiplier, live.targetFps, live.capped);
    const double fillTarget = pacing.fillTargetFps;
    const bool afterSkip = std::exchange(state->afterSkip, false);
    uint32_t requestedCount = 0;
    if (fillTarget > 0.0) {
        const uint32_t desired = fillCount(
            state->adaptive, fillTarget, allowedFrames);
        if (afterSkip) {
            // The skipped pair cannot be interpolated; carry a bounded amount
            // of the missed target into the next pair instead of losing it.
            state->adaptive.fillPacer.returnCredit(desired);
        } else {
            requestedCount = desired;
        }
    } else {
        requestedCount = afterSkip ? 0 : allowedFrames;
    }
    const uint32_t appImage = presentInfo->pImageIndices[0];
    if (appImage >= state->imageSync.size())
        return presentNext(fns, queue, presentInfo, nextPresent);
    ImageSync& imageSync = state->imageSync[appImage];

    // Never block inside present: on Wayland a blocking acquire consumes the
    // events the application's own event loop is waiting for. Use timeout 0
    // and generate as many frames as the swapchain can hand out right now.
    // Hidden swapchain images that the application's acquire path already
    // handed to the layer are consumed first so they are not stranded.
    std::array<uint32_t, openfg::kMaxInterpolatedFrames> generatedIndices{};
    std::array<VkSemaphore, openfg::kMaxInterpolatedFrames> generatedAcquire{};
    uint32_t generatedCount{};
    while (generatedCount < requestedCount) {
        openfg_layer::ReservedImage reserved;
        if (!openfg_layer::takeReservedImage(swapchain, reserved))
            break;
        if (reserved.index >= swapInfo.images.size() ||
            !reserved.acquireSemaphore)
            continue;
        generatedIndices[generatedCount] = reserved.index;
        generatedAcquire[generatedCount] = reserved.acquireSemaphore;
        generatedCount++;
    }
    for (uint32_t slot = generatedCount; slot < requestedCount; slot++) {
        VkResult acquireResult{};
        {
            openfg_layer::OptionalQueueLock queueLock;
            acquireResult = fns.acquireNextImage(
                fns.device, swapchain, 0, imageSync.acquire[slot], VK_NULL_HANDLE,
                &generatedIndices[slot]);
        }
        if (acquireResult != VK_SUCCESS && acquireResult != VK_SUBOPTIMAL_KHR)
            break;
        if (generatedIndices[slot] >= swapInfo.images.size())
            break;
        generatedAcquire[slot] = imageSync.acquire[slot];
        generatedCount = slot + 1;
    }
    if (generatedCount < requestedCount && fillTarget > 0.0)
        state->adaptive.fillPacer.returnCredit(requestedCount - generatedCount);
    state->adaptive.lastGenerated = generatedCount;
    // With none to insert the frame is still copied: the next one is
    // interpolated from it.
    state->adaptive.statusGenerated += generatedCount;
    if (generatedCount > 0 && state->adaptive.firstFramePending) {
        state->adaptive.firstFramePending = false;
        if (config.debug) {
            const double sinceStart = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() -
                state->adaptive.generationRequested).count();
            logLine("%s adaptive: first generated frame (%.1f ms after start, "
                "%u frame%s)\n", TAG, sinceStart, generatedCount,
                generatedCount == 1 ? "" : "s");
        }
    }

    state->overlay.frame(fns, generatedCount, swapInfo.format, swapInfo.extent,
        swapInfo.images,
        overlayInfo(config, live, state->adaptive.generating,
            state->adaptive.overheadMs, state->vrrCapable,
            state->vrrEnabled, state->queueGraphics),
        live.overlayOptions);

    const uint32_t layer = state->iteration % 2;
    if (activeConfig().debug && trace())
        std::fprintf(stderr, "%s frame %u: real=%u first-generated=%u (%u/%u frames), layer=%u\n",
            TAG, state->iteration, presentInfo->pImageIndices[0],
            generatedIndices[0], generatedCount, requestedCount, layer);

    recordCopy(fns, state->sourceCmd,
        swapInfo.images[presentInfo->pImageIndices[0]], 0,
        state->source, layer,
        swapInfo.extent, true, false, state->overlay);

    const uint64_t sourceSync = state->syncValue + 1;

    std::vector<uint64_t> waitValues(presentInfo->waitSemaphoreCount, 0);
    std::vector<VkPipelineStageFlags> waitStages(
        presentInfo->waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);

    VkSemaphore sourceSignals[2]{ imageSync.sourceDone, state->sync };
    uint64_t sourceSignalValues[2]{ 0, sourceSync };

    VkTimelineSemaphoreSubmitInfo sourceTimeline{};
    sourceTimeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    sourceTimeline.waitSemaphoreValueCount = presentInfo->waitSemaphoreCount;
    sourceTimeline.pWaitSemaphoreValues = waitValues.data();
    sourceTimeline.signalSemaphoreValueCount = 2;
    sourceTimeline.pSignalSemaphoreValues = sourceSignalValues;

    VkSubmitInfo sourceSubmit{};
    sourceSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    sourceSubmit.pNext = &sourceTimeline;
    sourceSubmit.waitSemaphoreCount = presentInfo->waitSemaphoreCount;
    sourceSubmit.pWaitSemaphores = presentInfo->pWaitSemaphores;
    sourceSubmit.pWaitDstStageMask = waitStages.data();
    sourceSubmit.commandBufferCount = 1;
    sourceSubmit.pCommandBuffers = &state->sourceCmd;
    sourceSubmit.signalSemaphoreCount = 2;
    sourceSubmit.pSignalSemaphores = sourceSignals;
    VkResult sourceSubmitResult{};
    {
        openfg_layer::OptionalQueueLock queueLock;
        sourceSubmitResult = fns.queueSubmit(queue, 1, &sourceSubmit,
            generatedCount == 0 ? state->fence : VK_NULL_HANDLE);
    }
    if (sourceSubmitResult != VK_SUCCESS) {
        setError(*state, "failed to submit source copy");
        return presentNext(fns, queue, presentInfo, nextPresent);
    }
    state->fencePending = generatedCount == 0;
    const auto sourceEnd = std::chrono::steady_clock::now();

    openfg_layer::PacedPresentExtras pacedExtras;
    const bool pacedRequested = openfg_layer::pacedPresentRequested();
    const bool pacedInfoSupported = pacedRequested &&
        openfg_layer::parsePacedPresentExtras(presentInfo, pacedExtras);
    const bool paceEligible = pacedRequested && generatedCount > 0 &&
        pacedInfoSupported && !config.presentTiming && !fns.presentId &&
        !state->failed;
    bool usePacedSequence = paceEligible && generatedCount > 1;
    openfg_layer::PacedPresentJob pacedJob;

    uint64_t generatedSync = sourceSync;
    try {
        state->context->dispatch(generatedCount);

        for (uint32_t i = 0; i < generatedCount; i++) {
            state->context->acquire();
            generatedSync++;

            // A present semaphore must stay tied to the swapchain image it
            // was presented with until that image is re-acquired. Hidden
            // swapchain images and application-visible indices progress
            // independently, so index this semaphore by the generated image,
            // not by the application's current image.
            if (generatedIndices[i] >= state->imageSync.size()) {
                setError(*state, "generated image index out of range");
                break;
            }
            ImageSync& generatedSyncState =
                state->imageSync[generatedIndices[i]];

            recordCopy(fns, state->destinationCmds[i],
                state->destination, i,
                swapInfo.images[generatedIndices[i]], 0,
                swapInfo.extent, false, true, state->overlay);

            VkSemaphore copyWaits[2]{ generatedAcquire[i], state->sync };
            uint64_t copyWaitValues[2]{ 0, generatedSync };

            VkTimelineSemaphoreSubmitInfo copyTimeline{};
            copyTimeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            copyTimeline.waitSemaphoreValueCount = 2;
            copyTimeline.pWaitSemaphoreValues = copyWaitValues;
            copyTimeline.signalSemaphoreValueCount = 1;
            uint64_t zeroSignal{0};
            copyTimeline.pSignalSemaphoreValues = &zeroSignal;

            std::array<VkPipelineStageFlags, 2> copyStages{
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
            };

            VkSubmitInfo copySubmit{};
            copySubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            copySubmit.pNext = &copyTimeline;
            copySubmit.waitSemaphoreCount = 2;
            copySubmit.pWaitSemaphores = copyWaits;
            copySubmit.pWaitDstStageMask = copyStages.data();
            copySubmit.commandBufferCount = 1;
            copySubmit.pCommandBuffers = &state->destinationCmds[i];
            copySubmit.signalSemaphoreCount = 1;
            copySubmit.pSignalSemaphores = &generatedSyncState.copyDone[0];
            const bool last = (i + 1 == generatedCount);
            VkResult copySubmitResult{};
            {
                openfg_layer::OptionalQueueLock queueLock;
                copySubmitResult = fns.queueSubmit(queue, 1, &copySubmit,
                    last ? state->fence : VK_NULL_HANDLE);
            }
            if (copySubmitResult != VK_SUCCESS) {
                setError(*state, "failed to submit generated frame copy");
                break;
            }
            if (last)
                state->fencePending = true;

            if (usePacedSequence) {
                pacedJob.entries[pacedJob.count++] = {
                    generatedSyncState.copyDone[0], generatedIndices[i], {}
                };
                continue;
            }

            VkPresentInfoKHR generatedPresent = *presentInfo;
            // The application's pNext chains describe its own present (IDs,
            // damage regions, modes); they do not apply to inserted frames.
            generatedPresent.pNext = nullptr;
            generatedPresent.waitSemaphoreCount = 1;
            generatedPresent.pWaitSemaphores = &generatedSyncState.copyDone[0];
            generatedPresent.swapchainCount = 1;
            generatedPresent.pSwapchains = &swapchain;
            generatedPresent.pImageIndices = &generatedIndices[i];
            generatedPresent.pResults = nullptr;
            const VkResult generatedResult = presentNext(fns, queue, &generatedPresent, nextPresent);
            if (generatedResult != VK_SUCCESS && generatedResult != VK_SUBOPTIMAL_KHR) {
                state->syncValue = generatedSync;
                state->iteration++;
                if (activeConfig().debug)
                    std::fprintf(stderr, "%s frame %u: generated present failed (%d)\n",
                        TAG, state->iteration, generatedResult);
                recordOverhead(state->adaptive,
                    std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - layerStart).count());
                VkPresentInfoKHR originalPresent = *presentInfo;
                originalPresent.waitSemaphoreCount = 1;
                originalPresent.pWaitSemaphores = &imageSync.sourceDone;
                presentNext(fns, queue, &originalPresent, nextPresent);
                return generatedResult;
            }
        }
    } catch (const std::exception& exception) {
        setError(*state, std::string("frame generation failed: ") + exception.what());
    }
    const auto generateEnd = std::chrono::steady_clock::now();

    bench.sample.generated = generatedCount;
    state->adaptive.reportGenerated += generatedCount;

    // A failed copy/generation cannot leave already-copied generated images
    // without a presentation; flush the submitted entries inline before the
    // real frame and fall back to the synchronous path.
    if (usePacedSequence &&
        (state->failed || pacedJob.count != generatedCount)) {
        for (uint32_t i = 0; i < pacedJob.count; i++) {
            VkPresentInfoKHR flush{};
            flush.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            flush.waitSemaphoreCount = 1;
            flush.pWaitSemaphores = &pacedJob.entries[i].wait;
            flush.swapchainCount = 1;
            flush.pSwapchains = &swapchain;
            flush.pImageIndices = &pacedJob.entries[i].imageIndex;
            (void)presentNext(fns, queue, &flush, nextPresent);
        }
        pacedJob.count = 0;
        usePacedSequence = false;
    }

    VkPresentInfoKHR originalPresent = *presentInfo;
    originalPresent.waitSemaphoreCount = 1;
    originalPresent.pWaitSemaphores = &imageSync.sourceDone;
    uint64_t appPresentId{};
    const auto copyEnd = std::chrono::steady_clock::now();
    VkResult originalResult = VK_SUCCESS;
    bool pacedSequenceSubmitted = false;
    if (usePacedSequence) {
        double holdMs = pacedHoldOverrideMs();
        if (!(holdMs > 0.0)) {
            const double frameMs = state->adaptive.intervalMs > 0.0
                ? state->adaptive.intervalMs : 16.67;
            holdMs = frameMs / static_cast<double>(generatedCount + 1);
        }
        holdMs = std::clamp(holdMs, 0.5, 25.0);
        pacedJob.entries[pacedJob.count++] = {
            imageSync.sourceDone, presentInfo->pImageIndices[0], pacedExtras
        };
        pacedJob.holdMs = holdMs;
        pacedJob.holdBeforeFirst = false;
        if (!state->paced) {
            state->paced = std::make_unique<openfg_layer::PacedPresenter>(
                nextPresent, queue, swapchain);
            if (config.debug) {
                logLine("%s paced present: first deferred sequence "
                    "(%u presents), hold %.2f ms\n", TAG,
                    pacedJob.count, holdMs);
            }
        }
        state->paced->submit(pacedJob);
        if (presentInfo->pResults)
            presentInfo->pResults[0] = VK_SUCCESS;
        originalResult = VK_SUCCESS;
        pacedSequenceSubmitted = true;
    }
    const bool paceRealFrame = !pacedSequenceSubmitted &&
        paceEligible && !state->failed && generatedCount == 1;
    if (pacedRequested && generatedCount > 0 && !paceRealFrame &&
        !pacedSequenceSubmitted && !state->paced &&
        !state->pacedFallbackLogged && config.debug) {
        state->pacedFallbackLogged = true;
        logLine("%s paced present fallback: pNext=%p pResults=%p "
            "infoSupported=%d timing=%d presentId=%d failed=%d\n", TAG,
            presentInfo->pNext, reinterpret_cast<void*>(presentInfo->pResults),
            pacedInfoSupported, config.presentTiming, fns.presentId,
            state->failed);
    }
    if (paceRealFrame) {
        double holdMs = pacedHoldOverrideMs();
        if (!(holdMs > 0.0)) {
            const double frameMs = state->adaptive.intervalMs > 0.0
                ? state->adaptive.intervalMs : 16.67;
            holdMs = frameMs / 2.0;
        }
        holdMs = std::clamp(holdMs, 0.5, 25.0);
        if (!state->paced) {
            state->paced = std::make_unique<openfg_layer::PacedPresenter>(
                nextPresent, queue, swapchain);
            if (config.debug) {
                logLine("%s paced present: first deferred real frame, "
                    "hold %.2f ms\n", TAG, holdMs);
            }
        }
        openfg_layer::PacedPresentJob job;
        job.entries[0] = {
            imageSync.sourceDone, presentInfo->pImageIndices[0], pacedExtras
        };
        job.count = 1;
        job.holdMs = holdMs;
        job.holdBeforeFirst = true;
        state->paced->submit(job);
        if (presentInfo->pResults)
            presentInfo->pResults[0] = VK_SUCCESS;
        originalResult = VK_SUCCESS;
    } else if (!pacedSequenceSubmitted) {
        originalResult = presentNext(
            fns, queue, &originalPresent, nextPresent, &appPresentId);
        if (appPresentId)
            state->adaptive.pendingPresents.emplace_back(appPresentId, layerStart);
    }
    const auto presentEnd = std::chrono::steady_clock::now();

    auto& path = state->adaptive;
    const double sourceMs = std::chrono::duration<double, std::milli>(
        sourceEnd - layerStart).count();
    const double generateMs = std::chrono::duration<double, std::milli>(
        generateEnd - sourceEnd).count();
    const double copyMs = std::chrono::duration<double, std::milli>(
        copyEnd - generateEnd).count();
    const double presentMs = std::chrono::duration<double, std::milli>(
        presentEnd - copyEnd).count();
    path.reportSourceMs += sourceMs;
    path.reportGenerateMs += generateMs;
    path.reportCopyMs += copyMs;
    path.reportPresentMs += presentMs;
    path.reportPathSamples++;
    bench.sample.sourceMs = sourceMs;
    bench.sample.generateMs = generateMs;
    bench.sample.copyMs = copyMs;
    bench.sample.presentMs = presentMs;
    bench.sample.pathValid = true;
    recordOverhead(path, std::chrono::duration<double, std::milli>(
        presentEnd - layerStart).count());

    state->syncValue = generatedSync;
    state->iteration++;

    if (activeConfig().debug && trace())
        std::fprintf(stderr, "%s frame %u: present original=%d\n",
            TAG, state->iteration, originalResult);

    return originalResult;
}

}
