/* SPDX-License-Identifier: MIT */

#include "sdl_presenter.hpp"

#include <vk>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#ifdef OPENFG_SCALER_HAVE_WAYLAND
#include <wayland-client.h>
#endif
#ifdef OPENFG_SCALER_HAVE_X11
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/shape.h>
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <cstring>

namespace openfg::scaler {
namespace {

    struct SwapchainSupport {
        vk::SurfaceCapabilitiesKHR capabilities;
        std::vector<vk::SurfaceFormatKHR> formats;
        std::vector<vk::PresentModeKHR> modes;
    };

    vk::SurfaceFormatKHR chooseFormat(
        const std::vector<vk::SurfaceFormatKHR>& formats
    ) {
        for (const auto& format : formats) {
            if ((format.format == vk::Format::eB8G8R8A8Unorm ||
                 format.format == vk::Format::eR8G8B8A8Unorm) &&
                format.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear)
                return format;
        }
        return formats.front();
    }

    vk::PresentModeKHR chooseMode(
        const std::vector<vk::PresentModeKHR>& modes,
        bool vsync
    ) {
        if (vsync)
            return vk::PresentModeKHR::eFifo;
        for (const auto mode : modes)
            if (mode == vk::PresentModeKHR::eImmediate)
                return mode;
        for (const auto mode : modes)
            if (mode == vk::PresentModeKHR::eMailbox)
                return mode;
        return vk::PresentModeKHR::eFifo;
    }

#ifdef OPENFG_SCALER_HAVE_WAYLAND
    struct WaylandRegistryState {
        wl_compositor* compositor{};
    };

    void registryGlobal(
        void* data,
        wl_registry* registry,
        uint32_t name,
        const char* interface,
        uint32_t version
    ) {
        auto* state = static_cast<WaylandRegistryState*>(data);
        if (!state->compositor &&
            std::strcmp(interface, wl_compositor_interface.name) == 0)
            state->compositor = static_cast<wl_compositor*>(
                wl_registry_bind(registry, name, &wl_compositor_interface,
                    std::min(version, 4U)));
    }

    void registryGlobalRemove(void*, wl_registry*, uint32_t) {}
#endif

    vk::CompositeAlphaFlagBitsKHR chooseAlpha(
        vk::CompositeAlphaFlagsKHR supported
    ) {
        if (supported & vk::CompositeAlphaFlagBitsKHR::eOpaque)
            return vk::CompositeAlphaFlagBitsKHR::eOpaque;
        if (supported & vk::CompositeAlphaFlagBitsKHR::ePreMultiplied)
            return vk::CompositeAlphaFlagBitsKHR::ePreMultiplied;
        if (supported & vk::CompositeAlphaFlagBitsKHR::ePostMultiplied)
            return vk::CompositeAlphaFlagBitsKHR::ePostMultiplied;
        return vk::CompositeAlphaFlagBitsKHR::eInherit;
    }

} // namespace

SdlPresenter::SdlPresenter(PresentOptions options)
    : options_{options}
{
    if (!SDL_Init(SDL_INIT_VIDEO))
        throw std::runtime_error(
            std::string("SDL init failed: ") + SDL_GetError());

    if (options_.monitor >= 0) {
        int displayCount = 0;
        SDL_DisplayID* displays = SDL_GetDisplays(&displayCount);
        if (displays && displayCount > 0) {
            const int index = std::clamp(
                options_.monitor, 0, displayCount - 1);
            SDL_Rect bounds{};
            if (SDL_GetDisplayBounds(displays[index], &bounds)) {
                hasMonitorBounds_ = true;
                monitorX_ = bounds.x;
                monitorY_ = bounds.y;
                monitorWidth_ = bounds.w;
                monitorHeight_ = bounds.h;
            }
        }
        SDL_free(displays);
    }

    SDL_PropertiesID props = SDL_CreateProperties();
    if (!props)
        throw std::runtime_error(
            std::string("SDL property creation failed: ") + SDL_GetError());
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING,
        options_.title.c_str());
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER,
        static_cast<Sint64>(options_.size.width));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER,
        static_cast<Sint64>(options_.size.height));
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    if (options_.fullscreen)
        SDL_SetBooleanProperty(props,
            SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
    if (options_.hidden)
        SDL_SetBooleanProperty(props,
            SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
    if (options_.clickThrough) {
        SDL_SetBooleanProperty(props,
            SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, false);
        SDL_SetBooleanProperty(props,
            SDL_PROP_WINDOW_CREATE_ALWAYS_ON_TOP_BOOLEAN, true);
    }
    if (hasMonitorBounds_) {
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER,
            static_cast<Sint64>(monitorX_));
        SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER,
            static_cast<Sint64>(monitorY_));
    }
    window_ = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    if (!window_)
        throw std::runtime_error(
            std::string("SDL window creation failed: ") + SDL_GetError());

    if (options_.clickThrough) {
        SDL_SetWindowFocusable(window_, false);
        SDL_SetWindowAlwaysOnTop(window_, true);
    }
}

SdlPresenter::~SdlPresenter()
{
    if (runtime_) {
        runtime_->device->waitIdle(runtime_->dld);
        destroySwapchain();
        pipeline_.destroy();
        available_ = {};
        renderFinished_ = {};
        fence_ = {};
        if (surface_) {
            runtime_->instance->destroySurfaceKHR(
                surface_, nullptr, runtime_->dld);
            surface_ = {};
        }
    }
    if (window_)
        SDL_DestroyWindow(window_);
#ifdef OPENFG_SCALER_HAVE_WAYLAND
    if (waylandCompositor_) {
        wl_compositor_destroy(waylandCompositor_);
        waylandCompositor_ = nullptr;
    }
#endif
    SDL_Quit();
}

std::vector<const char*> SdlPresenter::instanceExtensions() const
{
    Uint32 count{0};
    const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
    if (!names)
        throw std::runtime_error(
            std::string("SDL Vulkan extensions failed: ") + SDL_GetError());
    return { names, names + count };
}

bool SdlPresenter::createSurface(
    vk::Instance instance,
    vk::SurfaceKHR& surface
) {
    VkSurfaceKHR raw{};
    if (!SDL_Vulkan_CreateSurface(
            window_, static_cast<VkInstance>(instance), nullptr, &raw))
        return false;
    surface_ = vk::SurfaceKHR(raw);
    surface = surface_;
    return true;
}

bool SdlPresenter::init(Runtime& runtime, std::string& error)
{
    runtime_ = &runtime;
    presentTiming_ = options_.presentTiming;
    if (!createSwapchain(error))
        return false;
    pipeline_.init(runtime, format_, vk::ImageLayout::ePresentSrcKHR);
    pipelineReady_ = true;
    if (!createFramebuffers(error))
        return false;

    available_ = runtime.device->createSemaphoreUnique({}, nullptr, runtime.dld);
    renderFinished_ = runtime.device->createSemaphoreUnique({}, nullptr, runtime.dld);
    fence_ = runtime.device->createFenceUnique(
        { .flags = vk::FenceCreateFlagBits::eSignaled },
        nullptr, runtime.dld);
    return true;
}

bool SdlPresenter::createSwapchain(std::string& error)
{
    const auto capabilities =
        runtime_->physical.getSurfaceCapabilitiesKHR(surface_, runtime_->dld);
    const auto formats =
        runtime_->physical.getSurfaceFormatsKHR(surface_, runtime_->dld);
    const auto modes =
        runtime_->physical.getSurfacePresentModesKHR(surface_, runtime_->dld);
    if (formats.empty() || modes.empty()) {
        error = "the display does not expose a usable Vulkan surface";
        return false;
    }

    const auto format = chooseFormat(formats);
    format_ = format.format;

    vk::Extent2D extent = capabilities.currentExtent;
    if (extent.width == UINT32_MAX) {
        int width{0};
        int height{0};
        SDL_GetWindowSizeInPixels(window_, &width, &height);
        extent.width = static_cast<uint32_t>(std::max(1, width));
        extent.height = static_cast<uint32_t>(std::max(1, height));
        extent.width = std::clamp(extent.width,
            capabilities.minImageExtent.width,
            capabilities.maxImageExtent.width);
        extent.height = std::clamp(extent.height,
            capabilities.minImageExtent.height,
            capabilities.maxImageExtent.height);
    }
    extent_ = extent;

    uint32_t imageCount = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0)
        imageCount = std::min(imageCount, capabilities.maxImageCount);

    const vk::SwapchainCreateInfoKHR info{
        .surface = surface_,
        .minImageCount = imageCount,
        .imageFormat = format_,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent_,
        .imageArrayLayers = 1,
        .imageUsage = vk::ImageUsageFlagBits::eColorAttachment,
        .imageSharingMode = vk::SharingMode::eExclusive,
        .preTransform = capabilities.currentTransform,
        .compositeAlpha = chooseAlpha(capabilities.supportedCompositeAlpha),
        .presentMode = chooseMode(modes, options_.vsync),
        .clipped = true
    };
    swapchain_ = runtime_->device->createSwapchainKHRUnique(
        info, nullptr, runtime_->dld);
    images_ = runtime_->device->getSwapchainImagesKHR(
        *swapchain_, runtime_->dld);
    views_.clear();
    views_.reserve(images_.size());
    for (const auto image : images_) {
        views_.push_back(runtime_->device->createImageViewUnique({
            .image = image,
            .viewType = vk::ImageViewType::e2D,
            .format = format_,
            .subresourceRange = {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .levelCount = 1,
                .layerCount = 1
            }
        }, nullptr, runtime_->dld));
    }
    return true;
}

bool SdlPresenter::createFramebuffers(std::string& error)
{
    framebuffers_.clear();
    framebuffers_.reserve(views_.size());
    for (const auto& view : views_) {
        framebuffers_.push_back(runtime_->device->createFramebufferUnique({
            .renderPass = pipeline_.renderPass(),
            .attachmentCount = 1,
            .pAttachments = &*view,
            .width = extent_.width,
            .height = extent_.height,
            .layers = 1
        }, nullptr, runtime_->dld));
    }
    if (framebuffers_.empty()) {
        error = "swapchain has no images";
        return false;
    }
    return true;
}

void SdlPresenter::destroySwapchain()
{
    framebuffers_.clear();
    views_.clear();
    swapchain_ = {};
    images_.clear();
}

bool SdlPresenter::recreateSwapchain(std::string& error)
{
    runtime_->device->waitIdle(runtime_->dld);
    destroySwapchain();
    if (!createSwapchain(error))
        return false;
    if (pipelineReady_) {
        pipeline_.destroy();
        pipeline_.init(*runtime_, format_, vk::ImageLayout::ePresentSrcKHR);
    }
    return createFramebuffers(error);
}

bool SdlPresenter::acquire(PresentTarget& target, std::string& error)
{
    if (resizePending_) {
        resizePending_ = false;
        if (!recreateSwapchain(error))
            return false;
    }

    uint32_t index{0};
    auto result = runtime_->device->acquireNextImageKHR(
        *swapchain_, UINT64_MAX, *available_, nullptr, &index, runtime_->dld);
    if (result == vk::Result::eErrorOutOfDateKHR) {
        if (!recreateSwapchain(error))
            return false;
        result = runtime_->device->acquireNextImageKHR(
            *swapchain_, UINT64_MAX, *available_, nullptr, &index,
            runtime_->dld);
    }
    if (result == vk::Result::eSuboptimalKHR) {
        // The image and semaphore are valid; recreate after this frame.
        resizePending_ = true;
    } else if (result != vk::Result::eSuccess) {
        error = "swapchain image acquisition failed";
        return false;
    }

    imageIndex_ = index;
    target.image = images_[index];
    target.view = *views_[index];
    target.extent = extent_;
    return true;
}

void SdlPresenter::record(
    Runtime& runtime,
    vk::CommandBuffer command,
    vk::ImageView source,
    vk::Extent2D sourceExtent
) {
    pipeline_.record(runtime, command, *framebuffers_[imageIndex_],
        extent_, source, sourceExtent);
}

bool SdlPresenter::submit(
    vk::CommandBuffer command,
    vk::Semaphore readySemaphore,
    uint64_t readyValue,
    std::string& error
)
{
    command.end(runtime_->dld);
    runtime_->device->resetFences(*fence_, runtime_->dld);

    const vk::PipelineStageFlags waitStages[2]{
        vk::PipelineStageFlagBits::eColorAttachmentOutput,
        vk::PipelineStageFlagBits::eAllCommands
    };
    const vk::Semaphore waitSemaphores[2]{
        *available_, readySemaphore
    };
    uint64_t waitValues[2]{ 0, readyValue };
    uint64_t signalValue = 0;
    vk::TimelineSemaphoreSubmitInfo timelineInfo{};
    vk::SubmitInfo submitInfo{
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = waitSemaphores,
        .pWaitDstStageMask = waitStages,
        .commandBufferCount = 1,
        .pCommandBuffers = &command,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &*renderFinished_
    };
    if (readySemaphore) {
        timelineInfo.waitSemaphoreValueCount = 2;
        timelineInfo.pWaitSemaphoreValues = waitValues;
        timelineInfo.signalSemaphoreValueCount = 1;
        timelineInfo.pSignalSemaphoreValues = &signalValue;
        submitInfo.pNext = &timelineInfo;
        submitInfo.waitSemaphoreCount = 2;
    }
    runtime_->queue.submit(submitInfo, *fence_, runtime_->dld);

    uint64_t presentId = ++presentId_;
    const vk::PresentIdKHR presentIdInfo{
        .swapchainCount = 1,
        .pPresentIds = &presentId
    };
    const vk::PresentInfoKHR presentInfo{
        .pNext = presentTiming_ ? &presentIdInfo : nullptr,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &*renderFinished_,
        .swapchainCount = 1,
        .pSwapchains = &*swapchain_,
        .pImageIndices = &imageIndex_
    };
    auto result = runtime_->queue.presentKHR(
        presentInfo, runtime_->dld);
    if (result == vk::Result::eErrorOutOfDateKHR ||
        result == vk::Result::eSuboptimalKHR) {
        resizePending_ = true;
    } else if (result != vk::Result::eSuccess) {
        error = "present failed";
        return false;
    }

    if (presentTiming_) {
        result = runtime_->device->waitForPresentKHR(
            *swapchain_, presentId, UINT64_MAX, runtime_->dld);
        if (result == vk::Result::eErrorOutOfDateKHR ||
            result == vk::Result::eSuboptimalKHR) {
            resizePending_ = true;
        } else if (result != vk::Result::eSuccess) {
            error = "present wait failed";
            return false;
        }
    }
    return true;
}

bool SdlPresenter::waitSubmitted(std::string& error)
{
    if (!runtime_ || !fence_)
        return true;
    const auto fenceResult = runtime_->device->waitForFences(
        *fence_, true, UINT64_MAX, runtime_->dld);
    if (fenceResult != vk::Result::eSuccess) {
        error = "present fence wait failed";
        return false;
    }
    return true;
}

void SdlPresenter::setupClickThrough()
{
    if (!window_ || !options_.clickThrough)
        return;
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver)
        return;
#ifdef OPENFG_SCALER_HAVE_WAYLAND
    if (std::strcmp(driver, "wayland") == 0) {
        auto* display = static_cast<wl_display*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window_),
            SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr));
        auto* surface = static_cast<wl_surface*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window_),
            SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
        if (!display || !surface)
            return;

        WaylandRegistryState state;
        static const wl_registry_listener listener{
            .global = &registryGlobal,
            .global_remove = &registryGlobalRemove
        };
        wl_registry* registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &listener, &state);
        wl_display_roundtrip(display);
        wl_registry_destroy(registry);
        waylandCompositor_ = state.compositor;
        if (!waylandCompositor_)
            return;

        wl_region* empty = wl_compositor_create_region(waylandCompositor_);
        wl_surface_set_input_region(surface, empty);
        wl_surface_commit(surface);
        wl_region_destroy(empty);
        std::cout << "click-through: empty Wayland input region\n";
        return;
    }
#endif
#ifdef OPENFG_SCALER_HAVE_X11
    if (std::strcmp(driver, "x11") == 0) {
        auto* display = static_cast<Display*>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window_),
            SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr));
        const Window xwindow = static_cast<Window>(SDL_GetNumberProperty(
            SDL_GetWindowProperties(window_),
            SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
        if (!display || !xwindow)
            return;
        XWMHints* hints = XGetWMHints(display, xwindow);
        if (hints) {
            hints->flags |= InputHint;
            hints->input = False;
            XSetWMHints(display, xwindow, hints);
            XFree(hints);
        }
        XShapeCombineRectangles(display, xwindow, ShapeInput,
            0, 0, nullptr, 0, ShapeSet, Unsorted);
        XFlush(display);
        std::cout << "click-through: empty X11 input shape\n";
        return;
    }
#endif
}

void SdlPresenter::show()
{
    if (!window_)
        return;
    if (options_.monitor >= 0 && hasMonitorBounds_ &&
        !options_.fullscreen) {
        SDL_SetWindowPosition(window_, monitorX_, monitorY_);
    }
    SDL_ShowWindow(window_);
    if (options_.fullscreen && options_.monitor >= 0 &&
        hasMonitorBounds_) {
        SDL_SetWindowPosition(window_, monitorX_, monitorY_);
        SDL_SetWindowFullscreen(window_, true);
        SDL_SyncWindow(window_);
    }
    setupClickThrough();
}

void SdlPresenter::pollEvents()
{
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                close_ = true;
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                resizePending_ = true;
                break;
            case SDL_EVENT_KEY_DOWN:
                if (event.key.key == SDLK_ESCAPE)
                    close_ = true;
                break;
            default:
                break;
        }
    }
}

bool SdlPresenter::saveFrame(const std::string&, std::string& error)
{
    error = "frame dump is only available with --headless";
    return false;
}

} // namespace openfg::scaler
