/* SPDX-License-Identifier: MIT */

// Refresh detection for the presented-frame cap. The layer only needs the
// current mode of an active display, so this reads the connector id from
// sysfs and asks DRM for the encoder/CRTC behind it. Using the kernel UAPI
// directly keeps the layer free of a libdrm runtime dependency; systems
// without the headers simply compile the fallback below.

#include "display.hpp"

#include <cctype>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if __has_include(<drm/drm.h>) && __has_include(<drm/drm_mode.h>)
#include <drm/drm.h>
#include <drm/drm_mode.h>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#define OPENFG_HAVE_DRM_UAPI 1
#endif

namespace openfg_layer {

namespace {

    std::string readText(const std::filesystem::path& path) {
        std::ifstream file(path);
        std::string text;
        if (file.is_open())
            std::getline(file, text);
        while (!text.empty() &&
               (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
            text.pop_back();
        return text;
    }

    bool parseU32(std::string_view text, uint32_t& value) {
        if (text.empty())
            return false;
        const char* begin = text.data();
        const char* end = begin + text.size();
        const auto [ptr, error] = std::from_chars(begin, end, value);
        return error == std::errc{} && ptr == end;
    }

#ifdef OPENFG_HAVE_DRM_UAPI

    // A connector that is plugged in and has an active CRTC.
    constexpr uint32_t kConnected = 1;

    std::string pciSlot(const std::string& card) {
        std::ifstream file(
            std::filesystem::path("/sys/class/drm") / card / "device" / "uevent");
        std::string line;
        constexpr std::string_view prefix{"PCI_SLOT_NAME="};
        while (std::getline(file, line)) {
            if (line.starts_with(prefix))
                return line.substr(prefix.size());
        }
        return {};
    }

    struct ConnectorEntry {
        std::string card;
        std::string connector;
        std::filesystem::path path;
    };

    // Splits "card1-DP-2" into "card1" and "DP-2". Cards and render nodes do
    // not have a dash, so this also rejects them.
    bool parseConnectorEntry(const std::string& name, ConnectorEntry& entry) {
        constexpr std::string_view prefix{"card"};
        if (!name.starts_with(prefix))
            return false;
        const size_t dash = name.find('-');
        if (dash == std::string::npos || dash == prefix.size())
            return false;
        for (size_t i = prefix.size(); i < dash; i++) {
            if (name[i] < '0' || name[i] > '9')
                return false;
        }
        entry.card = name.substr(0, dash);
        entry.connector = name.substr(dash + 1);
        return !entry.connector.empty();
    }

    std::string lower(std::string_view text) {
        std::string result(text);
        for (char& c : result)
            c = static_cast<char>(
                std::tolower(static_cast<unsigned char>(c)));
        return result;
    }

    /// Read a scalar (range/enum) property from a DRM object. Returns nullopt
    /// when the object, property or ioctl is unavailable. Read-only: this
    /// never writes DRM state.
    std::optional<uint64_t> readObjectProperty(int fd, uint32_t objectId,
        uint32_t objectType, std::string_view wanted) {
        drm_mode_obj_get_properties query{};
        query.obj_id = objectId;
        query.obj_type = objectType;
        if (::ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &query) < 0)
            return std::nullopt;
        uint32_t count = query.count_props;
        for (int attempt = 0; attempt < 2 && count > 0; attempt++) {
            std::vector<uint32_t> ids(count);
            std::vector<uint64_t> values(count);
            drm_mode_obj_get_properties list{};
            list.obj_id = objectId;
            list.obj_type = objectType;
            list.count_props = count;
            list.props_ptr = static_cast<uint64_t>(
                reinterpret_cast<uintptr_t>(ids.data()));
            list.prop_values_ptr = static_cast<uint64_t>(
                reinterpret_cast<uintptr_t>(values.data()));
            if (::ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &list) < 0)
                return std::nullopt;
            if (list.count_props != count) {
                count = list.count_props;
                continue;
            }
            const std::string target = lower(wanted);
            for (uint32_t i = 0; i < count; i++) {
                drm_mode_get_property property{};
                property.prop_id = ids[i];
                if (::ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &property) < 0)
                    continue;
                const std::string name(property.name,
                    ::strnlen(property.name, DRM_PROP_NAME_LEN));
                if (lower(name) == target)
                    return values[i];
            }
            return std::nullopt;
        }
        return std::nullopt;
    }

    std::optional<std::pair<bool, bool>> readVrrState(int fd,
        uint32_t connectorId, uint32_t crtcId) {
        const auto capable = readObjectProperty(fd, connectorId,
            DRM_MODE_OBJECT_CONNECTOR, "vrr_capable");
        const auto enabled = readObjectProperty(fd, crtcId,
            DRM_MODE_OBJECT_CRTC, "VRR_ENABLED");
        if (!capable && !enabled)
            return std::nullopt;
        return std::pair<bool, bool>{
            capable.value_or(0) != 0,
            enabled.value_or(0) != 0
        };
    }

    std::optional<DisplayInfo> queryDrm(
        const std::string& pciAddress,
        uint32_t width,
        uint32_t height
    ) {
        std::error_code error;
        std::filesystem::directory_iterator iterator("/sys/class/drm", error);
        if (error)
            return std::nullopt;

        std::vector<ConnectorEntry> connectors;
        std::set<std::string> cards;
        for (const auto& entry : iterator) {
            const std::string name = entry.path().filename().string();
            ConnectorEntry connector;
            if (!parseConnectorEntry(name, connector))
                continue;
            connector.path = entry.path();
            cards.insert(connector.card);
            connectors.push_back(std::move(connector));
        }
        if (connectors.empty())
            return std::nullopt;

        // If the Vulkan device has a PCI address, prefer the card that owns
        // it. Some containers only expose render nodes, in which case every
        // card is considered and the mode/extent match decides.
        std::map<std::string, bool> cardMatches;
        bool haveCardMatch{false};
        for (const std::string& card : cards) {
            const bool matches = !pciAddress.empty() && pciSlot(card) == pciAddress;
            cardMatches[card] = matches;
            haveCardMatch = haveCardMatch || matches;
        }
        const bool filterCards = !pciAddress.empty() && haveCardMatch;

        std::map<std::string, int> descriptors;
        auto descriptorFor = [&descriptors](const std::string& card) {
            auto it = descriptors.find(card);
            if (it != descriptors.end())
                return it->second;
            const std::string path = "/dev/dri/" + card;
            const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            descriptors[card] = fd;
            return fd;
        };

        std::vector<DisplayInfo> candidates;

        for (const ConnectorEntry& connector : connectors) {
            if (filterCards && !cardMatches[connector.card])
                continue;
            if (readText(connector.path / "status") != "connected")
                continue;

            uint32_t connectorId{};
            if (!parseU32(readText(connector.path / "connector_id"), connectorId))
                continue;

            const int fd = descriptorFor(connector.card);
            if (fd < 0)
                continue;

            drm_mode_get_connector drmConnector{};
            drmConnector.connector_id = connectorId;
            if (::ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &drmConnector) < 0)
                continue;
            if (drmConnector.connection != kConnected || !drmConnector.encoder_id)
                continue;

            drm_mode_get_encoder encoder{};
            encoder.encoder_id = drmConnector.encoder_id;
            if (::ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &encoder) < 0 ||
                !encoder.crtc_id)
                continue;

            drm_mode_crtc crtc{};
            crtc.crtc_id = encoder.crtc_id;
            if (::ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc) < 0 || !crtc.mode_valid)
                continue;

            const drm_mode_modeinfo& mode = crtc.mode;
            if (!mode.htotal || !mode.vtotal || !mode.hdisplay || !mode.vdisplay)
                continue;

            double refresh = static_cast<double>(mode.clock) * 1000.0 /
                (static_cast<double>(mode.htotal) * mode.vtotal);
            if (mode.flags & DRM_MODE_FLAG_INTERLACE)
                refresh *= 2.0;
            if (!(refresh > 0.0))
                continue;

            const auto vrr = readVrrState(fd, connectorId, encoder.crtc_id);
            candidates.push_back({
                refresh,
                mode.hdisplay,
                mode.vdisplay,
                connector.connector,
                vrr ? vrr->first : false,
                vrr ? vrr->second : false,
                connector.card,
                connectorId,
                encoder.crtc_id
            });
        }

        for (const auto& entry : descriptors) {
            if (entry.second >= 0)
                ::close(entry.second);
        }

        const DisplayInfo* best{};
        bool bestIsExact{false};
        for (const DisplayInfo& candidate : candidates) {
            const bool exact =
                candidate.width == width && candidate.height == height;
            if (!best ||
                (exact && !bestIsExact) ||
                (exact == bestIsExact &&
                 candidate.refreshHz > best->refreshHz)) {
                best = &candidate;
                bestIsExact = exact;
            }
        }
        if (best)
            return *best;
        return std::nullopt;
    }

#endif

}

bool refreshDisplayVrr(DisplayInfo& info) {
#ifdef OPENFG_HAVE_DRM_UAPI
    if (info.card.empty() || info.connectorId == 0)
        return false;
    const std::string path = "/dev/dri/" + info.card;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const auto vrr = readVrrState(fd, info.connectorId, info.crtcId);
    ::close(fd);
    if (!vrr)
        return false;
    info.vrrCapable = vrr->first;
    info.vrrEnabled = vrr->second;
    return true;
#else
    (void)info;
    return false;
#endif
}

std::optional<DisplayInfo> queryDisplayRefresh(
    const std::string& pciAddress,
    uint32_t width,
    uint32_t height
) {
    if (const char* overrideValue = std::getenv("OPENFG_REFRESH");
        overrideValue && *overrideValue) {
        char* end{};
        const double refresh = std::strtod(overrideValue, &end);
        if (end && *end == '\0' && refresh > 0.0) {
            DisplayInfo info;
            info.refreshHz = refresh;
            info.connector = "OPENFG_REFRESH";
#ifdef OPENFG_HAVE_DRM_UAPI
            if (const auto drm = queryDrm(pciAddress, width, height)) {
                info.vrrCapable = drm->vrrCapable;
                info.vrrEnabled = drm->vrrEnabled;
            }
#endif
            return info;
        }
    }

#ifdef OPENFG_HAVE_DRM_UAPI
    return queryDrm(pciAddress, width, height);
#else
    (void)pciAddress;
    (void)width;
    (void)height;
    return std::nullopt;
#endif
}

}
