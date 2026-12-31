/* SPDX-License-Identifier: MIT */

// Headless integration smoke test for the implicit OpenFG layer.
//
// The test creates a VK_EXT_headless_surface swapchain, renders a short
// animated clear-colour sequence, presents it through the layer, and fails on
// any Vulkan validation error. It loads the build-tree layer through a test
// manifest with a unique name so an installed implicit layer is not stacked on
// top of it. Sanitizer builds can run this as an ordinary executable.

#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#include <unistd.h>

#ifndef OPENFG_TEST_LAYER_NAME
#define OPENFG_TEST_LAYER_NAME "VK_LAYER_OPENFG_frame_generation_test"
#endif
#ifndef OPENFG_TEST_LAYER_DIR
#define OPENFG_TEST_LAYER_DIR "."
#endif

namespace {

    constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

    struct Settings {
        bool srgb{true};
        std::string generator{"ffx"};
        std::string presentMode{"keep"};
        VkPresentModeKHR requestedPresentMode{VK_PRESENT_MODE_FIFO_KHR};
        unsigned minSourceFps{0};
        bool latencyGovernor{false};
        bool presentTiming{false};
        uint32_t multiplier{2};
        bool performance{true};
        uint32_t frames{24};
        uint32_t width{160};
        uint32_t height{90};
        bool expectValidation{true};
    };

    struct DebugState {
        uint32_t errors{};
        uint32_t warnings{};
        uint32_t infos{};
    };

    VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT type,
        const VkDebugUtilsMessengerCallbackDataEXT* data,
        void* user
    ) {
        auto* state = static_cast<DebugState*>(user);
        if (!state || !data)
            return VK_FALSE;

        const bool error =
            (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0;
        const bool warning =
            (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0;
        if (error)
            state->errors++;
        else if (warning)
            state->warnings++;
        else
            state->infos++;

        if (!error && !warning)
            return VK_FALSE;

        const char* kind =
            (type & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) != 0
                ? "validation"
                : (type & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT) != 0
                    ? "performance"
                    : "general";
        std::fprintf(stderr, "[%s] %s %s: %s\n",
            error ? "validation-error" : "validation-warning", kind,
            data->pMessageIdName ? data->pMessageIdName : "?",
            data->pMessage ? data->pMessage : "");
        return VK_FALSE;
    }

    bool extensionAvailable(
        const std::vector<VkExtensionProperties>& properties,
        const char* name
    ) {
        for (const auto& property : properties) {
            if (std::strcmp(property.extensionName, name) == 0)
                return true;
        }
        return false;
    }

    bool layerAvailable(const char* name) {
        uint32_t count{};
        if (vkEnumerateInstanceLayerProperties(&count, nullptr) != VK_SUCCESS)
            return false;
        std::vector<VkLayerProperties> properties(count);
        if (vkEnumerateInstanceLayerProperties(&count, properties.data()) != VK_SUCCESS)
            return false;
        for (const auto& property : properties) {
            if (std::strcmp(property.layerName, name) == 0)
                return true;
        }
        return false;
    }

    std::string makeTempDir() {
        char pattern[] = "/tmp/openfg-headless-XXXXXX";
        const char* path = mkdtemp(pattern);
        if (!path) {
            std::perror("mkdtemp");
            std::exit(2);
        }
        return path;
    }

    void writeFile(const std::filesystem::path& path, const std::string& text) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) {
            std::fprintf(stderr, "cannot write %s\n", path.string().c_str());
            std::exit(2);
        }
        file << text;
    }

    std::string readFile(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary);
        std::ostringstream stream;
        stream << file.rdbuf();
        return stream.str();
    }

    int run(const Settings& settings) {
        const std::string tempDir = makeTempDir();
        const std::filesystem::path configPath =
            std::filesystem::path(tempDir) / "conf.toml";
        const std::filesystem::path logPath =
            std::filesystem::path(tempDir) / "layer.log";

        std::ostringstream config;
        config
            << "[openfg]\n"
            << "enabled = true\n"
            << "gpu = \"auto\"\n"
            << "cross_gpu = false\n"
            << "multiplier = " << settings.multiplier << "\n"
            << "fill_fps = 0\n"
            << "overlay = false\n"
            << "target_fps = 0\n"
            << "max_presented_fps = 0\n"
            << "performance_mode = " << (settings.performance ? "true" : "false") << "\n"
            << "generator = \"" << settings.generator << "\"\n"
            << "pacing = \"adaptive\"\n"
            << "extra_swapchain_images = \"auto\"\n"
            << "present_mode = \"" << settings.presentMode << "\"\n"
            << "min_source_fps = " << settings.minSourceFps << "\n"
            << "latency_governor = "
            << (settings.latencyGovernor ? "true" : "false") << "\n"
            << "present_timing = " << (settings.presentTiming ? "true" : "false") << "\n"
            << "benchmark = false\n"
            << "debug = true\n";
        writeFile(configPath, config.str());

        // Keep the test away from the user's saved games, profiles, themes and
        // runtime status files. DISABLE_OPENFG=1 disables the installed implicit
        // manifest; the test manifest deliberately has no disable_environment.
        setenv("DISABLE_OPENFG", "1", 1);
        setenv("OPENFG_CONFIG", configPath.c_str(), 1);
        setenv("OPENFG_LOG", logPath.c_str(), 1);
        const std::filesystem::path xdg =
            std::filesystem::path(tempDir) / "xdg";
        setenv("XDG_CONFIG_HOME", xdg.c_str(), 1);
        setenv("XDG_STATE_HOME", (xdg / "state").c_str(), 1);
        setenv("XDG_RUNTIME_DIR", (xdg / "runtime").c_str(), 1);
        std::filesystem::create_directories(xdg / "state");
        std::filesystem::create_directories(xdg / "runtime");

        // The Vulkan loader reads VK_ADD_LAYER_PATH before main(), so CTest
        // supplies the build-tree manifest directory in the test command.
        const std::string buildDir = OPENFG_TEST_LAYER_DIR;

        uint32_t extensionCount{};
        if (vkEnumerateInstanceExtensionProperties(nullptr, &extensionCount, nullptr) !=
            VK_SUCCESS) {
            std::fprintf(stderr, "cannot enumerate instance extensions\n");
            return 2;
        }
        std::vector<VkExtensionProperties> extensions(extensionCount);
        vkEnumerateInstanceExtensionProperties(
            nullptr, &extensionCount, extensions.data());
        if (!extensionAvailable(extensions, VK_KHR_SURFACE_EXTENSION_NAME) ||
            !extensionAvailable(extensions, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME)) {
            std::fprintf(stderr, "skip: VK_EXT_headless_surface is unavailable\n");
            return 77;
        }
        const bool debugUtils =
            extensionAvailable(extensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

        if (!layerAvailable(OPENFG_TEST_LAYER_NAME)) {
            std::fprintf(stderr,
                "fail: test layer %s not found; set VK_ADD_LAYER_PATH=%s\n",
                OPENFG_TEST_LAYER_NAME, buildDir.c_str());
            return 2;
        }
        const bool validation = layerAvailable(kValidationLayer);
        if (settings.expectValidation && !validation) {
            std::fprintf(stderr,
                "note: %s not installed; running headless smoke without it\n",
                kValidationLayer);
        }

        std::vector<const char*> enabledLayers;
        enabledLayers.push_back(OPENFG_TEST_LAYER_NAME);
        if (validation)
            enabledLayers.push_back(kValidationLayer);

        std::vector<const char*> enabledExtensions{
            VK_KHR_SURFACE_EXTENSION_NAME,
            VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME
        };
        if (debugUtils)
            enabledExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

        VkApplicationInfo application{};
        application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        application.pApplicationName = "openfg-headless-test";
        application.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
        application.pEngineName = "openfg";
        application.engineVersion = VK_MAKE_VERSION(1, 0, 0);
        application.apiVersion = VK_API_VERSION_1_3;

        VkInstanceCreateInfo instanceInfo{};
        instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instanceInfo.pApplicationInfo = &application;
        instanceInfo.enabledLayerCount =
            static_cast<uint32_t>(enabledLayers.size());
        instanceInfo.ppEnabledLayerNames = enabledLayers.data();
        instanceInfo.enabledExtensionCount =
            static_cast<uint32_t>(enabledExtensions.size());
        instanceInfo.ppEnabledExtensionNames = enabledExtensions.data();

        VkInstance instance{VK_NULL_HANDLE};
        VkResult result = vkCreateInstance(&instanceInfo, nullptr, &instance);
        if (result != VK_SUCCESS) {
            std::fprintf(stderr, "vkCreateInstance failed: %d\n",
                static_cast<int>(result));
            std::filesystem::remove_all(tempDir);
            return 2;
        }

        DebugState debugState;
        VkDebugUtilsMessengerEXT messenger{VK_NULL_HANDLE};
        auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        auto destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (debugUtils && createMessenger) {
            VkDebugUtilsMessengerCreateInfoEXT messengerInfo{};
            messengerInfo.sType =
                VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
            messengerInfo.messageSeverity =
                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            messengerInfo.messageType =
                VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            messengerInfo.pfnUserCallback = debugCallback;
            messengerInfo.pUserData = &debugState;
            createMessenger(instance, &messengerInfo, nullptr, &messenger);
        }

        auto fail = [&](const std::string& message, int code = 2) {
            std::fprintf(stderr, "FAIL: %s\n", message.c_str());
            std::fprintf(stderr,
                "validation errors=%u warnings=%u\n",
                debugState.errors, debugState.warnings);
            if (messenger && destroyMessenger)
                destroyMessenger(instance, messenger, nullptr);
            vkDestroyInstance(instance, nullptr);
            std::filesystem::remove_all(tempDir);
            return code;
        };

        auto createHeadless =
            reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
                vkGetInstanceProcAddr(instance, "vkCreateHeadlessSurfaceEXT"));
        if (!createHeadless)
            return fail("vkCreateHeadlessSurfaceEXT missing");
        VkHeadlessSurfaceCreateInfoEXT headlessInfo{};
        headlessInfo.sType =
            VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
        VkSurfaceKHR surface{VK_NULL_HANDLE};
        if (createHeadless(instance, &headlessInfo, nullptr, &surface) !=
            VK_SUCCESS)
            return fail("vkCreateHeadlessSurfaceEXT failed");

        uint32_t physicalCount{};
        if (vkEnumeratePhysicalDevices(instance, &physicalCount, nullptr) !=
            VK_SUCCESS || physicalCount == 0)
            return fail("no Vulkan physical device");
        std::vector<VkPhysicalDevice> physicalDevices(physicalCount);
        vkEnumeratePhysicalDevices(
            instance, &physicalCount, physicalDevices.data());

        VkPhysicalDevice physical{VK_NULL_HANDLE};
        uint32_t queueFamily{UINT32_MAX};
        for (VkPhysicalDevice candidate : physicalDevices) {
            uint32_t queueCount{};
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &queueCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(queueCount);
            vkGetPhysicalDeviceQueueFamilyProperties(
                candidate, &queueCount, families.data());
            for (uint32_t i = 0; i < queueCount; i++) {
                if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                    continue;
                VkBool32 supported{VK_FALSE};
                if (vkGetPhysicalDeviceSurfaceSupportKHR(
                        candidate, i, surface, &supported) == VK_SUCCESS &&
                    supported == VK_TRUE) {
                    physical = candidate;
                    queueFamily = i;
                    break;
                }
            }
            if (physical != VK_NULL_HANDLE)
                break;
        }
        if (physical == VK_NULL_HANDLE)
            return fail("no graphics+present queue for headless surface");

        VkPhysicalDeviceProperties deviceProperties{};
        vkGetPhysicalDeviceProperties(physical, &deviceProperties);
        std::printf("device: %s\n", deviceProperties.deviceName);

        uint32_t formatCount{};
        if (vkGetPhysicalDeviceSurfaceFormatsKHR(
                physical, surface, &formatCount, nullptr) != VK_SUCCESS ||
            formatCount == 0)
            return fail("no surface formats");
        std::vector<VkSurfaceFormatKHR> formats(formatCount);
        vkGetPhysicalDeviceSurfaceFormatsKHR(
            physical, surface, &formatCount, formats.data());
        const VkFormat wantedFormat =
            settings.srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
        VkSurfaceFormatKHR surfaceFormat{};
        bool haveFormat{false};
        for (const auto& format : formats) {
            if (format.format == wantedFormat) {
                surfaceFormat = format;
                haveFormat = true;
                break;
            }
        }
        if (!haveFormat) {
            std::fprintf(stderr,
                "skip: headless surface has no %s format\n",
                settings.srgb ? "sRGB" : "UNORM");
            if (messenger && destroyMessenger)
                destroyMessenger(instance, messenger, nullptr);
            vkDestroySurfaceKHR(instance, surface, nullptr);
            vkDestroyInstance(instance, nullptr);
            std::filesystem::remove_all(tempDir);
            return 77;
        }

        VkSurfaceCapabilitiesKHR capabilities{};
        if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
                physical, surface, &capabilities) != VK_SUCCESS)
            return fail("no surface capabilities");

        bool mailboxSupported{false};
        bool requestedModeSupported{false};
        {
            uint32_t modeCount{};
            if (vkGetPhysicalDeviceSurfacePresentModesKHR(
                    physical, surface, &modeCount, nullptr) == VK_SUCCESS &&
                modeCount > 0) {
                std::vector<VkPresentModeKHR> modes(modeCount);
                if (vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface,
                        &modeCount, modes.data()) == VK_SUCCESS) {
                    mailboxSupported =
                        std::find(modes.begin(), modes.end(),
                            VK_PRESENT_MODE_MAILBOX_KHR) != modes.end();
                    requestedModeSupported =
                        std::find(modes.begin(), modes.end(),
                            settings.requestedPresentMode) != modes.end();
                }
            }
        }
        if (!requestedModeSupported) {
            std::fprintf(stderr, "skip: requested present mode unsupported\n");
            if (messenger && destroyMessenger)
                destroyMessenger(instance, messenger, nullptr);
            vkDestroySurfaceKHR(instance, surface, nullptr);
            vkDestroyInstance(instance, nullptr);
            std::filesystem::remove_all(tempDir);
            return 77;
        }
        const VkPresentModeKHR requestedPresentMode =
            settings.requestedPresentMode;

        VkExtent2D extent{settings.width, settings.height};
        if (capabilities.currentExtent.width != UINT32_MAX) {
            extent = capabilities.currentExtent;
        } else {
            extent.width = std::clamp(extent.width,
                capabilities.minImageExtent.width,
                capabilities.maxImageExtent.width);
            extent.height = std::clamp(extent.height,
                capabilities.minImageExtent.height,
                capabilities.maxImageExtent.height);
        }

        VkPhysicalDeviceVulkan12Features features12{};
        features12.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        features12.timelineSemaphore = VK_TRUE;
        VkPhysicalDeviceFeatures2 features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext = &features12;
        vkGetPhysicalDeviceFeatures2(physical, &features);
        if (!features12.timelineSemaphore) {
            std::fprintf(stderr, "skip: timeline semaphores unavailable\n");
            if (messenger && destroyMessenger)
                destroyMessenger(instance, messenger, nullptr);
            vkDestroySurfaceKHR(instance, surface, nullptr);
            vkDestroyInstance(instance, nullptr);
            std::filesystem::remove_all(tempDir);
            return 77;
        }

        const float priority = 1.0F;
        VkDeviceQueueCreateInfo queueInfo{};
        queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfo.queueFamilyIndex = queueFamily;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &priority;

        const char* deviceExtensions[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
        VkPhysicalDeviceVulkan12Features enabled12{};
        enabled12.sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        enabled12.timelineSemaphore = VK_TRUE;
        VkDeviceCreateInfo deviceInfo{};
        deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        deviceInfo.pNext = &enabled12;
        deviceInfo.queueCreateInfoCount = 1;
        deviceInfo.pQueueCreateInfos = &queueInfo;
        deviceInfo.enabledExtensionCount = 1;
        deviceInfo.ppEnabledExtensionNames = deviceExtensions;

        VkDevice device{VK_NULL_HANDLE};
        result = vkCreateDevice(physical, &deviceInfo, nullptr, &device);
        if (result != VK_SUCCESS)
            return fail("vkCreateDevice failed: " + std::to_string(result));
        VkQueue queue{VK_NULL_HANDLE};
        vkGetDeviceQueue(device, queueFamily, 0, &queue);

        VkCompositeAlphaFlagBitsKHR compositeAlpha =
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if (!(capabilities.supportedCompositeAlpha &
                VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
            for (VkCompositeAlphaFlagBitsKHR candidate : {
                     VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                     VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
                     VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR }) {
                if (capabilities.supportedCompositeAlpha & candidate) {
                    compositeAlpha = candidate;
                    break;
                }
            }
        }

        uint32_t requestedImages = std::max(3U, capabilities.minImageCount);
        if (capabilities.maxImageCount > 0)
            requestedImages = std::min(requestedImages,
                capabilities.maxImageCount);

        VkSwapchainCreateInfoKHR swapchainInfo{};
        swapchainInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        swapchainInfo.surface = surface;
        swapchainInfo.minImageCount = requestedImages;
        swapchainInfo.imageFormat = surfaceFormat.format;
        swapchainInfo.imageColorSpace = surfaceFormat.colorSpace;
        swapchainInfo.imageExtent = extent;
        swapchainInfo.imageArrayLayers = 1;
        swapchainInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        swapchainInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        swapchainInfo.preTransform = capabilities.currentTransform;
        swapchainInfo.compositeAlpha = compositeAlpha;
        swapchainInfo.presentMode = requestedPresentMode;
        swapchainInfo.clipped = VK_TRUE;
        VkSwapchainKHR swapchain{VK_NULL_HANDLE};
        result = vkCreateSwapchainKHR(device, &swapchainInfo, nullptr, &swapchain);
        if (result != VK_SUCCESS)
            return fail("vkCreateSwapchainKHR failed: " + std::to_string(result));

        uint32_t imageCount{};
        result = vkGetSwapchainImagesKHR(device, swapchain, &imageCount, nullptr);
        if (result != VK_SUCCESS || imageCount == 0)
            return fail("vkGetSwapchainImagesKHR count failed");
        std::vector<VkImage> images(imageCount);
        result = vkGetSwapchainImagesKHR(
            device, swapchain, &imageCount, images.data());
        if (result != VK_SUCCESS && result != VK_INCOMPLETE)
            return fail("vkGetSwapchainImagesKHR failed");

        // The layer hides extra images on sRGB swapchains; the application's
        // count and acquire indices must stay at the requested visible count.
        if (settings.srgb && imageCount != requestedImages) {
            return fail("sRGB hidden swapchain exposed " +
                std::to_string(imageCount) + " images instead of " +
                std::to_string(requestedImages));
        }
        if (settings.srgb) {
            uint32_t smallCount = 1;
            VkImage one{VK_NULL_HANDLE};
            const VkResult small = vkGetSwapchainImagesKHR(
                device, swapchain, &smallCount, &one);
            if (small != VK_INCOMPLETE || smallCount != 1 || one != images[0]) {
                return fail("hidden vkGetSwapchainImagesKHR small query mismatch");
            }
        }

        VkAttachmentDescription attachment{};
        attachment.format = surfaceFormat.format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference attachmentRef{};
        attachmentRef.attachment = 0;
        attachmentRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &attachmentRef;
        VkRenderPassCreateInfo renderPassInfo{};
        renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        renderPassInfo.attachmentCount = 1;
        renderPassInfo.pAttachments = &attachment;
        renderPassInfo.subpassCount = 1;
        renderPassInfo.pSubpasses = &subpass;
        VkRenderPass renderPass{VK_NULL_HANDLE};
        result = vkCreateRenderPass(device, &renderPassInfo, nullptr, &renderPass);
        if (result != VK_SUCCESS)
            return fail("vkCreateRenderPass failed");

        std::vector<VkImageView> views(imageCount, VK_NULL_HANDLE);
        std::vector<VkFramebuffer> framebuffers(imageCount, VK_NULL_HANDLE);
        for (uint32_t i = 0; i < imageCount; i++) {
            VkImageViewCreateInfo viewInfo{};
            viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            viewInfo.image = images[i];
            viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            viewInfo.format = surfaceFormat.format;
            viewInfo.subresourceRange = {
                VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1
            };
            if (vkCreateImageView(device, &viewInfo, nullptr, &views[i]) !=
                VK_SUCCESS)
                return fail("vkCreateImageView failed");
            VkFramebufferCreateInfo framebufferInfo{};
            framebufferInfo.sType =
                VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            framebufferInfo.renderPass = renderPass;
            framebufferInfo.attachmentCount = 1;
            framebufferInfo.pAttachments = &views[i];
            framebufferInfo.width = extent.width;
            framebufferInfo.height = extent.height;
            framebufferInfo.layers = 1;
            if (vkCreateFramebuffer(
                    device, &framebufferInfo, nullptr, &framebuffers[i]) !=
                VK_SUCCESS)
                return fail("vkCreateFramebuffer failed");
        }

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = queueFamily;
        VkCommandPool commandPool{VK_NULL_HANDLE};
        if (vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool) !=
            VK_SUCCESS)
            return fail("vkCreateCommandPool failed");
        VkCommandBuffer commandBuffer{VK_NULL_HANDLE};
        VkCommandBufferAllocateInfo commandInfo{};
        commandInfo.sType =
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        commandInfo.commandPool = commandPool;
        commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commandInfo.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(
                device, &commandInfo, &commandBuffer) != VK_SUCCESS)
            return fail("vkAllocateCommandBuffers failed");

        VkSemaphoreCreateInfo semaphoreInfo{};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkSemaphore acquireSemaphore{VK_NULL_HANDLE};
        if (vkCreateSemaphore(
                device, &semaphoreInfo, nullptr, &acquireSemaphore) !=
            VK_SUCCESS)
            return fail("vkCreateSemaphore failed");
        std::vector<VkSemaphore> doneSemaphores(imageCount, VK_NULL_HANDLE);
        for (VkSemaphore& semaphore : doneSemaphores) {
            if (vkCreateSemaphore(
                    device, &semaphoreInfo, nullptr, &semaphore) != VK_SUCCESS)
                return fail("vkCreateSemaphore failed");
        }
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        VkFence frameFence{VK_NULL_HANDLE};
        if (vkCreateFence(device, &fenceInfo, nullptr, &frameFence) !=
            VK_SUCCESS)
            return fail("vkCreateFence failed");

        const auto started = std::chrono::steady_clock::now();
        for (uint32_t frame = 0; frame < settings.frames; frame++) {
            uint32_t imageIndex = UINT32_MAX;
            result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                acquireSemaphore, VK_NULL_HANDLE, &imageIndex);
            if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
                return fail("vkAcquireNextImageKHR failed: " +
                    std::to_string(result));
            if (imageIndex >= imageCount) {
                return fail("acquired hidden/out-of-range image index " +
                    std::to_string(imageIndex));
            }

            vkResetCommandBuffer(commandBuffer, 0);
            VkCommandBufferBeginInfo beginInfo{};
            beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            beginInfo.flags =
                VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (vkBeginCommandBuffer(commandBuffer, &beginInfo) !=
                VK_SUCCESS)
                return fail("vkBeginCommandBuffer failed");

            const float phase =
                static_cast<float>(frame) / static_cast<float>(settings.frames);
            VkClearValue clear{};
            clear.color.float32[0] = 0.05F + 0.5F * phase;
            clear.color.float32[1] = 0.15F;
            clear.color.float32[2] = 0.85F - 0.5F * phase;
            clear.color.float32[3] = 1.0F;
            VkRenderPassBeginInfo passInfo{};
            passInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            passInfo.renderPass = renderPass;
            passInfo.framebuffer = framebuffers[imageIndex];
            passInfo.renderArea = { { 0, 0 }, extent };
            passInfo.clearValueCount = 1;
            passInfo.pClearValues = &clear;
            vkCmdBeginRenderPass(
                commandBuffer, &passInfo, VK_SUBPASS_CONTENTS_INLINE);
            vkCmdEndRenderPass(commandBuffer);
            if (vkEndCommandBuffer(commandBuffer) != VK_SUCCESS)
                return fail("vkEndCommandBuffer failed");

            VkPipelineStageFlags waitStage =
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.waitSemaphoreCount = 1;
            submit.pWaitSemaphores = &acquireSemaphore;
            submit.pWaitDstStageMask = &waitStage;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &commandBuffer;
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &doneSemaphores[imageIndex];
            if (vkQueueSubmit(queue, 1, &submit, frameFence) != VK_SUCCESS)
                return fail("vkQueueSubmit failed");
            if (vkWaitForFences(
                    device, 1, &frameFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
                return fail("vkWaitForFences failed");
            if (vkResetFences(device, 1, &frameFence) != VK_SUCCESS)
                return fail("vkResetFences failed");

            VkPresentInfoKHR present{};
            present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
            present.waitSemaphoreCount = 1;
            present.pWaitSemaphores = &doneSemaphores[imageIndex];
            present.swapchainCount = 1;
            present.pSwapchains = &swapchain;
            present.pImageIndices = &imageIndex;
            result = vkQueuePresentKHR(queue, &present);
            if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
                return fail("vkQueuePresentKHR failed: " +
                    std::to_string(result));
        }

        if (vkDeviceWaitIdle(device) != VK_SUCCESS)
            return fail("vkDeviceWaitIdle failed");
        const double elapsedMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count();

        for (VkFramebuffer framebuffer : framebuffers)
            vkDestroyFramebuffer(device, framebuffer, nullptr);
        for (VkImageView view : views)
            vkDestroyImageView(device, view, nullptr);
        vkDestroyRenderPass(device, renderPass, nullptr);
        vkDestroySwapchainKHR(device, swapchain, nullptr);
        vkDestroyCommandPool(device, commandPool, nullptr);
        vkDestroyFence(device, frameFence, nullptr);
        vkDestroySemaphore(device, acquireSemaphore, nullptr);
        for (VkSemaphore semaphore : doneSemaphores)
            vkDestroySemaphore(device, semaphore, nullptr);
        vkDestroyDevice(device, nullptr);
        vkDestroySurfaceKHR(instance, surface, nullptr);

        const std::string layerLog = readFile(logPath);
        if (layerLog.find("backend on ") == std::string::npos ||
            layerLog.find("swapchain format:") == std::string::npos) {
            std::fprintf(stderr, "layer log did not show backend startup:\n%s\n",
                layerLog.c_str());
            return fail("layer did not initialize its generator");
        }
        if (settings.presentMode == "mailbox" && mailboxSupported &&
            layerLog.find("present mode: MAILBOX") == std::string::npos) {
            return fail("mailbox present mode was not applied");
        }
        if (const char* paced = std::getenv("OPENFG_PACED_PRESENT");
            paced && *paced && std::strcmp(paced, "0") != 0 &&
            layerLog.find("paced presentation enabled") == std::string::npos) {
            return fail("paced presentation was not enabled");
        }

        if (messenger && destroyMessenger)
            destroyMessenger(instance, messenger, nullptr);
        vkDestroyInstance(instance, nullptr);

        std::printf(
            "ok: %s %ux%u requested=%u visible=%u frames=%u %.1f ms, "
            "validation=%s errors=%u warnings=%u\n",
            settings.srgb ? "sRGB-hidden" : "UNORM-visible",
            extent.width, extent.height, requestedImages, imageCount,
            settings.frames, elapsedMs,
            validation ? "on" : "off", debugState.errors,
            debugState.warnings);

        std::filesystem::remove_all(tempDir);
        if (debugState.errors > 0) {
            std::fprintf(stderr, "FAIL: %u validation error(s)\n",
                debugState.errors);
            return 1;
        }
        return 0;
    }

    bool parseArgs(int argc, char** argv, Settings& settings) {
        for (int i = 1; i < argc; i++) {
            const std::string_view arg = argv[i];
            if (arg == "--srgb" && i + 1 < argc) {
                settings.srgb = std::string_view(argv[++i]) != "0";
            } else if (arg == "--generator" && i + 1 < argc) {
                settings.generator = argv[++i];
            } else if (arg == "--performance" && i + 1 < argc) {
                settings.performance = std::string_view(argv[++i]) != "0";
            } else if (arg == "--present-mode" && i + 1 < argc) {
                settings.presentMode = argv[++i];
            } else if (arg == "--request-present-mode" && i + 1 < argc) {
                const std::string_view mode = argv[++i];
                if (mode == "immediate")
                    settings.requestedPresentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
                else if (mode == "fifo-relaxed")
                    settings.requestedPresentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
                else
                    settings.requestedPresentMode = VK_PRESENT_MODE_FIFO_KHR;
            } else if (arg == "--min-source-fps" && i + 1 < argc) {
                settings.minSourceFps = static_cast<unsigned>(
                    std::max(0, std::atoi(argv[++i])));
            } else if (arg == "--latency-governor" && i + 1 < argc) {
                settings.latencyGovernor =
                    std::string_view(argv[++i]) != "0";
            } else if (arg == "--present-timing" && i + 1 < argc) {
                settings.presentTiming =
                    std::string_view(argv[++i]) != "0";
            } else if (arg == "--multiplier" && i + 1 < argc) {
                settings.multiplier = static_cast<uint32_t>(std::clamp(
                    std::atoi(argv[++i]), 2, 4));
            } else if (arg == "--frames" && i + 1 < argc) {
                settings.frames = static_cast<uint32_t>(
                    std::max(1, std::atoi(argv[++i])));
            } else if (arg == "--size" && i + 2 < argc) {
                settings.width = static_cast<uint32_t>(
                    std::max(16, std::atoi(argv[++i])));
                settings.height = static_cast<uint32_t>(
                    std::max(16, std::atoi(argv[++i])));
            } else if (arg == "--no-validation") {
                settings.expectValidation = false;
            } else {
                std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
                return false;
            }
        }
        return true;
    }

}

int main(int argc, char** argv) {
    Settings settings;
    if (!parseArgs(argc, argv, settings)) {
        std::fprintf(stderr,
            "usage: %s [--srgb 0|1] [--generator NAME] [--performance 0|1] "
            "[--present-mode keep|mailbox] "
            "[--request-present-mode fifo|fifo-relaxed|immediate] "
            "[--min-source-fps N] [--latency-governor 0|1] "
            "[--present-timing 0|1] "
            "[--multiplier 2|3|4] [--frames N] [--size W H]\n",
            argv[0]);
        return 2;
    }
    return run(settings);
}
