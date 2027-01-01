/* SPDX-License-Identifier: MIT */

#include "pipewire.hpp"

#include "vkutil/vkutil.hpp"

#include <pipewire/keys.h>
#include <pipewire/pipewire.h>
#include <pipewire/stream.h>
#include <pipewire/thread-loop.h>
#include <spa/param/video/raw-utils.h>
#include <spa/pod/builder.h>
#include <spa/buffer/meta.h>
#include <spa/pod/vararg.h>
#include <spa/utils/hook.h>

#include <dbus/dbus.h>

#include <fcntl.h>
#ifdef OPENFG_SCALER_HAVE_DRM_SYNCOBJ
#include <drm.h>
#include <xf86drm.h>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace openfg::scaler {
namespace {

    constexpr const char* PORTAL_BUS = "org.freedesktop.portal.Desktop";
    constexpr const char* PORTAL_PATH = "/org/freedesktop/portal/desktop";
    constexpr const char* PORTAL_SCREENCAST =
        "org.freedesktop.portal.ScreenCast";

    struct PortalResponse {
        bool done{false};
        uint32_t code{1};
        std::string session;
        std::string restoreToken;
        uint32_t node{0};
        bool hasNode{false};
    };

    std::string methodToken(const char* method, unsigned counter)
    {
        std::string token = "openfg_";
        token += method;
        token += "_";
        token += std::to_string(counter);
        return token;
    }

    std::filesystem::path tokenPath(const std::string& capture)
    {
        std::filesystem::path base;
        if (const char* state = std::getenv("XDG_STATE_HOME"); state && *state)
            base = state;
        else if (const char* home = std::getenv("HOME"); home && *home)
            base = std::filesystem::path(home) / ".local" / "state";
        else
            return std::filesystem::path("/tmp") /
                ("openfg-portal-" + capture + "-token");
        return base / "openfg" / ("portal-" + capture + "-token");
    }

    std::string loadToken(const std::string& capture)
    {
        std::ifstream file{tokenPath(capture)};
        std::string token;
        if (file)
            std::getline(file, token);
        while (!token.empty() &&
               (token.back() == '\n' || token.back() == '\r' ||
                token.back() == ' '))
            token.pop_back();
        return token;
    }

    void saveToken(const std::string& capture, const std::string& token)
    {
        if (token.empty())
            return;
        const auto path = tokenPath(capture);
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        std::ofstream file{path, std::ios::trunc};
        if (!file)
            return;
        file << token << "\n";
        file.close();
        std::filesystem::permissions(path,
            std::filesystem::perms::owner_read |
            std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace, error);
    }

    void forgetToken(const std::string& capture)
    {
        std::error_code error;
        std::filesystem::remove(tokenPath(capture), error);
    }

    struct Portal {
        DBusConnection* connection{};
        PortalResponse response;
        std::string session;
        std::string restoreToken;
        uint32_t node{0};
        unsigned counter{0};

        ~Portal() { close(); }

        bool open(std::string& error)
        {
            DBusError dbusError;
            dbus_error_init(&dbusError);
            connection = dbus_bus_get(DBUS_BUS_SESSION, &dbusError);
            if (!connection) {
                error = "cannot connect to the session bus: ";
                error += dbusError.message ? dbusError.message : "unknown";
                dbus_error_free(&dbusError);
                return false;
            }
            dbus_connection_add_filter(
                connection, &Portal::filter, this, nullptr);
            return true;
        }

        void close()
        {
            if (!connection)
                return;
            dbus_connection_remove_filter(
                connection, &Portal::filter, this);
            dbus_connection_unref(connection);
            connection = nullptr;
        }

        std::string uniqueSender() const
        {
            const char* name = dbus_bus_get_unique_name(connection);
            std::string sender = name ? name : "";
            if (!sender.empty() && sender.front() == ':')
                sender.erase(sender.begin());
            std::replace(sender.begin(), sender.end(), '.', '_');
            return sender;
        }

        bool addMatch(const std::string& path, std::string& error)
        {
            DBusError dbusError;
            dbus_error_init(&dbusError);
            const std::string rule =
                "type='signal',interface='org.freedesktop.portal.Request',"
                "member='Response',path='" + path + "'";
            dbus_bus_add_match(connection, rule.c_str(), &dbusError);
            dbus_connection_flush(connection);
            if (dbus_error_is_set(&dbusError)) {
                error = dbusError.message ? dbusError.message : "D-Bus match";
                dbus_error_free(&dbusError);
                return false;
            }
            return true;
        }

        void removeMatch(const std::string& path)
        {
            DBusError dbusError;
            dbus_error_init(&dbusError);
            const std::string rule =
                "type='signal',interface='org.freedesktop.portal.Request',"
                "member='Response',path='" + path + "'";
            dbus_bus_remove_match(connection, rule.c_str(), &dbusError);
            if (dbus_error_is_set(&dbusError))
                dbus_error_free(&dbusError);
            dbus_connection_flush(connection);
        }

        static DBusHandlerResult filter(
            DBusConnection*,
            DBusMessage* message,
            void* userData
        ) {
            auto* self = static_cast<Portal*>(userData);
            if (!dbus_message_is_signal(message,
                    "org.freedesktop.portal.Request", "Response"))
                return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

            DBusMessageIter iter;
            if (!dbus_message_iter_init(message, &iter))
                return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
            if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_UINT32)
                return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;

            PortalResponse response;
            dbus_message_iter_get_basic(&iter, &response.code);
            dbus_message_iter_next(&iter);
            if (dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_ARRAY)
                self->parseResults(&iter, response);
            response.done = true;
            self->response = response;
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        void parseResults(DBusMessageIter* iter, PortalResponse& result)
        {
            DBusMessageIter dictionary;
            dbus_message_iter_recurse(iter, &dictionary);
            while (dbus_message_iter_get_arg_type(&dictionary) ==
                   DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter entry;
                dbus_message_iter_recurse(&dictionary, &entry);
                const char* key{};
                if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING)
                    break;
                dbus_message_iter_get_basic(&entry, &key);
                dbus_message_iter_next(&entry);
                DBusMessageIter variant;
                dbus_message_iter_recurse(&entry, &variant);
                const int type = dbus_message_iter_get_arg_type(&variant);

                if (std::strcmp(key, "session_handle") == 0 &&
                    type == DBUS_TYPE_STRING) {
                    const char* value{};
                    dbus_message_iter_get_basic(&variant, &value);
                    result.session = value ? value : "";
                } else if (std::strcmp(key, "restore_token") == 0 &&
                           type == DBUS_TYPE_STRING) {
                    const char* value{};
                    dbus_message_iter_get_basic(&variant, &value);
                    result.restoreToken = value ? value : "";
                } else if (std::strcmp(key, "streams") == 0 &&
                           type == DBUS_TYPE_ARRAY) {
                    DBusMessageIter streams;
                    dbus_message_iter_recurse(&variant, &streams);
                    if (dbus_message_iter_get_arg_type(&streams) ==
                        DBUS_TYPE_STRUCT) {
                        DBusMessageIter stream;
                        dbus_message_iter_recurse(&streams, &stream);
                        uint32_t id{};
                        if (dbus_message_iter_get_arg_type(&stream) ==
                            DBUS_TYPE_UINT32) {
                            dbus_message_iter_get_basic(&stream, &id);
                            result.node = id;
                            result.hasNode = true;
                        }
                    }
                }
                dbus_message_iter_next(&dictionary);
            }
        }

        using AppendArgs =
            std::function<void(DBusMessageIter&, const std::string&)>;

        bool request(
            const char* method,
            const AppendArgs& append,
            int timeoutMs,
            std::string& error
        ) {
            const std::string token = methodToken(method, ++counter);
            const std::string requestObject =
                "/org/freedesktop/portal/desktop/request/" +
                uniqueSender() + "/" + token;

            response = {};
            if (!addMatch(requestObject, error))
                return false;

            DBusMessage* message = dbus_message_new_method_call(
                PORTAL_BUS, PORTAL_PATH, PORTAL_SCREENCAST, method);
            if (!message) {
                removeMatch(requestObject);
                error = "cannot allocate a portal D-Bus message";
                return false;
            }
            DBusMessageIter args;
            dbus_message_iter_init_append(message, &args);
            append(args, token);

            DBusError dbusError;
            dbus_error_init(&dbusError);
            DBusMessage* reply = dbus_connection_send_with_reply_and_block(
                connection, message, 10000, &dbusError);
            dbus_message_unref(message);
            if (!reply) {
                error = std::string(method) + ": " +
                    (dbusError.message ? dbusError.message : "no reply");
                dbus_error_free(&dbusError);
                removeMatch(requestObject);
                return false;
            }

            DBusMessageIter replyIter;
            std::string actualPath;
            if (dbus_message_iter_init(reply, &replyIter) &&
                dbus_message_iter_get_arg_type(&replyIter) ==
                    DBUS_TYPE_OBJECT_PATH) {
                const char* path{};
                dbus_message_iter_get_basic(&replyIter, &path);
                actualPath = path ? path : "";
            }
            dbus_message_unref(reply);

            if (!actualPath.empty() && actualPath != requestObject) {
                if (!addMatch(actualPath, error)) {
                    removeMatch(requestObject);
                    return false;
                }
            }

            const auto deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(timeoutMs);
            while (!response.done) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    error = std::string(method) +
                        ": portal request timed out";
                    break;
                }
                if (!dbus_connection_read_write_dispatch(connection, 50)) {
                    error = std::string(method) +
                        ": session bus disconnected";
                    break;
                }
            }

            if (!actualPath.empty() && actualPath != requestObject)
                removeMatch(actualPath);
            removeMatch(requestObject);

            if (!response.done)
                return false;
            if (response.code != 0) {
                error = std::string(method) + ": portal response code " +
                    std::to_string(response.code);
                return false;
            }
            if (!response.session.empty())
                session = response.session;
            if (!response.restoreToken.empty())
                restoreToken = response.restoreToken;
            if (response.hasNode)
                node = response.node;
            return true;
        }

        static void addString(
            DBusMessageIter& dictionary,
            const char* key,
            const std::string& value
        ) {
            DBusMessageIter entry;
            DBusMessageIter variant;
            dbus_message_iter_open_container(
                &dictionary, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
            dbus_message_iter_append_basic(
                &entry, DBUS_TYPE_STRING, &key);
            dbus_message_iter_open_container(
                &entry, DBUS_TYPE_VARIANT, "s", &variant);
            const char* text = value.c_str();
            dbus_message_iter_append_basic(
                &variant, DBUS_TYPE_STRING, &text);
            dbus_message_iter_close_container(&entry, &variant);
            dbus_message_iter_close_container(&dictionary, &entry);
        }

        static void addBool(
            DBusMessageIter& dictionary,
            const char* key,
            bool value
        ) {
            DBusMessageIter entry;
            DBusMessageIter variant;
            dbus_message_iter_open_container(
                &dictionary, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
            dbus_message_iter_append_basic(
                &entry, DBUS_TYPE_STRING, &key);
            dbus_message_iter_open_container(
                &entry, DBUS_TYPE_VARIANT, "b", &variant);
            const dbus_bool_t flag = value ? TRUE : FALSE;
            dbus_message_iter_append_basic(
                &variant, DBUS_TYPE_BOOLEAN, &flag);
            dbus_message_iter_close_container(&entry, &variant);
            dbus_message_iter_close_container(&dictionary, &entry);
        }

        static void addUint32(
            DBusMessageIter& dictionary,
            const char* key,
            uint32_t value
        ) {
            DBusMessageIter entry;
            DBusMessageIter variant;
            dbus_message_iter_open_container(
                &dictionary, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
            dbus_message_iter_append_basic(
                &entry, DBUS_TYPE_STRING, &key);
            dbus_message_iter_open_container(
                &entry, DBUS_TYPE_VARIANT, "u", &variant);
            dbus_message_iter_append_basic(
                &variant, DBUS_TYPE_UINT32, &value);
            dbus_message_iter_close_container(&entry, &variant);
            dbus_message_iter_close_container(&dictionary, &entry);
        }

        bool createSession(std::string& error)
        {
            return request("CreateSession",
                [](DBusMessageIter& args, const std::string& token) {
                    DBusMessageIter dictionary;
                    dbus_message_iter_open_container(
                        &args, DBUS_TYPE_ARRAY, "{sv}", &dictionary);
                    addString(dictionary, "handle_token", token);
                    addString(dictionary, "session_handle_token", token);
                    dbus_message_iter_close_container(&args, &dictionary);
                }, 60000, error);
        }

        bool selectSources(bool window, std::string& error)
        {
            const uint32_t types = window ? 2U : 1U;
            return request("SelectSources",
                [this, types](DBusMessageIter& args,
                              const std::string& token) {
                    const char* handle = session.c_str();
                    dbus_message_iter_append_basic(
                        &args, DBUS_TYPE_OBJECT_PATH, &handle);
                    DBusMessageIter dictionary;
                    dbus_message_iter_open_container(
                        &args, DBUS_TYPE_ARRAY, "{sv}", &dictionary);
                    addString(dictionary, "handle_token", token);
                    addUint32(dictionary, "types", types);
                    addBool(dictionary, "multiple", false);
                    addUint32(dictionary, "cursor_mode", 1);
                    if (!restoreToken.empty())
                        addString(dictionary, "restore_token", restoreToken);
                    addUint32(dictionary, "persist_mode", 2);
                    dbus_message_iter_close_container(&args, &dictionary);
                }, 60000, error);
        }

        bool start(std::string& error)
        {
            return request("Start",
                [this](DBusMessageIter& args, const std::string& token) {
                    const char* handle = session.c_str();
                    dbus_message_iter_append_basic(
                        &args, DBUS_TYPE_OBJECT_PATH, &handle);
                    const char* parent = "";
                    dbus_message_iter_append_basic(
                        &args, DBUS_TYPE_STRING, &parent);
                    DBusMessageIter dictionary;
                    dbus_message_iter_open_container(
                        &args, DBUS_TYPE_ARRAY, "{sv}", &dictionary);
                    addString(dictionary, "handle_token", token);
                    dbus_message_iter_close_container(&args, &dictionary);
                }, 120000, error);
        }

        bool openRemote(int& fd, std::string& error)
        {
            DBusMessage* message = dbus_message_new_method_call(
                PORTAL_BUS, PORTAL_PATH, PORTAL_SCREENCAST,
                "OpenPipeWireRemote");
            if (!message) {
                error = "cannot allocate a portal D-Bus message";
                return false;
            }
            DBusMessageIter args;
            dbus_message_iter_init_append(message, &args);
            const char* handle = session.c_str();
            dbus_message_iter_append_basic(
                &args, DBUS_TYPE_OBJECT_PATH, &handle);
            DBusMessageIter dictionary;
            dbus_message_iter_open_container(
                &args, DBUS_TYPE_ARRAY, "{sv}", &dictionary);
            dbus_message_iter_close_container(&args, &dictionary);

            DBusError dbusError;
            dbus_error_init(&dbusError);
            DBusMessage* reply = dbus_connection_send_with_reply_and_block(
                connection, message, 10000, &dbusError);
            dbus_message_unref(message);
            if (!reply) {
                error = std::string("OpenPipeWireRemote: ") +
                    (dbusError.message ? dbusError.message : "no reply");
                dbus_error_free(&dbusError);
                return false;
            }

            DBusMessageIter replyIter;
            if (!dbus_message_iter_init(reply, &replyIter) ||
                dbus_message_iter_get_arg_type(&replyIter) !=
                    DBUS_TYPE_UNIX_FD) {
                error = "OpenPipeWireRemote returned no file descriptor";
                dbus_message_unref(reply);
                return false;
            }
            int remote = -1;
            dbus_message_iter_get_basic(&replyIter, &remote);
            dbus_message_unref(reply);
            if (remote < 0) {
                error = "OpenPipeWireRemote returned an invalid descriptor";
                return false;
            }
            fd = remote;
            return true;
        }
    };

    struct ImportedImage {
        vk::UniqueImage image;
        vk::UniqueDeviceMemory memory;
        int fd{-1};

        ~ImportedImage() { reset(); }

        void reset()
        {
            image = {};
            memory = {};
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        }
    };

} // namespace

struct PipeWireSource::Impl {
    struct RingImage {
        vk::UniqueImage image;
        vk::UniqueDeviceMemory memory;
        vk::UniqueImageView view;
    };

    struct Queued {
        pw_buffer* buffer{};
        uint64_t timestamp{};
    };

    struct PendingBuffer {
        pw_buffer* buffer{};
    };

    Runtime& runtime;
    vk::Extent2D wanted;
    vk::Rect2D crop;
    bool cropSet{false};
    bool useDmaBuf{true};
    bool forgetToken{false};
    std::string capture;
    std::string description;

    Portal portal;
    bool pipewireInitialized{false};
    pw_thread_loop* loop{};
    pw_context* context{};
    pw_core* core{};
    pw_stream* stream{};
    pw_stream_events events{};
    spa_hook hook{};

    std::mutex mutex;
    std::condition_variable condition;
    std::deque<Queued> queue;
    bool formatReady{false};
    bool buffersAnnounced{false};
    bool failed{false};
    bool stopping{false};
    std::string error;

    vk::Extent2D extent{};
    vk::Extent2D captureExtent{};
    vk::Format format{vk::Format::eUndefined};
    uint64_t modifier{0};
    uint32_t spaFormat{0};

    struct CachedImport {
        std::unique_ptr<ImportedImage> image;
        int fd{-1};
        uint32_t offset{};
        uint32_t size{};
        int32_t stride{};
        uint64_t modifier{};
        vk::Extent2D extent{};
        vk::Format format{vk::Format::eUndefined};
    };

    std::array<RingImage, 3> ring;
    std::unordered_map<const spa_buffer*, CachedImport> imports;
    std::array<bool, 3> initialized{};
    bool ringReady{false};
    bool reportedMode{false};
    int nextSlot{0};
    uint64_t sequence{0};
    bool asyncGate{false};
    std::string recordInputPath;
    std::ofstream recordInput;
    std::ofstream recordClock;
    uint64_t recordedFrames{0};
    vk::UniqueSemaphore copyTimeline;
    std::array<vk::UniqueFence, 3> copyFences;
    std::array<bool, 3> copyPending{};
    std::array<PendingBuffer, 3> pendingBuffers;
    int drmFd{-1};
    bool drmSyncSupported{false};

    vk::UniqueCommandPool commandPool;
    vk::UniqueCommandBuffer command;
    vk::UniqueFence fence;
    vk::UniqueBuffer staging;
    vk::UniqueDeviceMemory stagingMemory;
    void* stagingMapped{};
    vk::DeviceSize stagingSize{};

    Impl(Runtime& runtimeValue, vk::Extent2D wantedValue,
         std::string captureValue, vk::Rect2D cropValue, bool cropSetValue,
         bool useDmaBufValue, bool forgetTokenValue, bool asyncGateValue,
         std::string recordInputPathValue)
        : runtime{runtimeValue},
          wanted{wantedValue},
          crop{cropValue},
          cropSet{cropSetValue},
          useDmaBuf{useDmaBufValue},
          forgetToken{forgetTokenValue},
          capture{std::move(captureValue)},
          asyncGate{asyncGateValue && runtimeValue.asyncCompute},
          recordInputPath{std::move(recordInputPathValue)}
    {
        if (!recordInputPath.empty()) {
            recordInput.open(recordInputPath,
                std::ios::binary | std::ios::trunc);
            if (!recordInput)
                throw std::runtime_error(
                    "cannot open record-input file " + recordInputPath);
            recordClock.open(recordInputPath + ".tsv",
                std::ios::binary | std::ios::trunc);
            if (!recordClock)
                throw std::runtime_error(
                    "cannot open record-input clock file");
        }
    }

    ~Impl() { stop(); }

    void fail(std::string message)
    {
        std::lock_guard lock{mutex};
        failed = true;
        error = std::move(message);
        condition.notify_all();
    }

    static std::optional<vk::Format> toVulkan(uint32_t format)
    {
        switch (format) {
            case SPA_VIDEO_FORMAT_BGRx:
            case SPA_VIDEO_FORMAT_BGRA:
                return vk::Format::eB8G8R8A8Unorm;
            case SPA_VIDEO_FORMAT_RGBx:
            case SPA_VIDEO_FORMAT_RGBA:
                return vk::Format::eR8G8B8A8Unorm;
            default:
                return std::nullopt;
        }
    }

    static const char* formatName(uint32_t format)
    {
        switch (format) {
            case SPA_VIDEO_FORMAT_BGRx: return "BGRx";
            case SPA_VIDEO_FORMAT_BGRA: return "BGRA";
            case SPA_VIDEO_FORMAT_RGBx: return "RGBx";
            case SPA_VIDEO_FORMAT_RGBA: return "RGBA";
            default: return "unknown";
        }
    }

    void openDrmSyncDevice()
    {
#ifdef OPENFG_SCALER_HAVE_DRM_SYNCOBJ
        for (int index = 128; index < 136; ++index) {
            const std::string path = "/dev/dri/renderD" +
                std::to_string(index);
            const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
            if (fd < 0)
                continue;
            uint64_t syncobj = 0;
            uint64_t timeline = 0;
            if (drmGetCap(fd, DRM_CAP_SYNCOBJ, &syncobj) == 0 &&
                drmGetCap(fd, DRM_CAP_SYNCOBJ_TIMELINE, &timeline) == 0 &&
                syncobj && timeline) {
                drmFd = fd;
                drmSyncSupported = true;
                return;
            }
            ::close(fd);
        }
#endif
        drmFd = -1;
        drmSyncSupported = false;
    }

    static spa_meta_sync_timeline* findSyncTimeline(spa_buffer* buffer)
    {
        if (!buffer)
            return nullptr;
        return static_cast<spa_meta_sync_timeline*>(
            spa_buffer_find_meta_data(buffer, SPA_META_SyncTimeline,
                sizeof(spa_meta_sync_timeline)));
    }

#ifdef OPENFG_SCALER_HAVE_DRM_SYNCOBJ
    static int importSyncobjFd(
        int drmFd,
        int objFd,
        uint32_t* handle,
        uint32_t flags
    ) {
        drm_syncobj_handle request{};
        request.fd = objFd;
        request.flags = flags;
        if (::ioctl(drmFd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &request) != 0)
            return -1;
        *handle = request.handle;
        return 0;
    }
#endif

    bool waitExplicitAcquire(
        const spa_buffer* buffer,
        std::string& error
    ) {
        auto* timeline = findSyncTimeline(const_cast<spa_buffer*>(buffer));
        if (!timeline || timeline->acquire_point == 0)
            return true;
        if (!buffer || buffer->n_datas < 3) {
            error = "PipeWire explicit sync buffer is missing syncobj data";
            return false;
        }
#ifdef OPENFG_SCALER_HAVE_DRM_SYNCOBJ
        if (!drmSyncSupported || drmFd < 0) {
            error = "PipeWire provided explicit sync metadata but no DRM "
                "syncobj device is available";
            return false;
        }
        const spa_data& acquire = buffer->datas[buffer->n_datas - 2];
        if (acquire.type != SPA_DATA_SyncObj || acquire.fd < 0) {
            error = "PipeWire explicit acquire syncobj is missing";
            return false;
        }
        uint32_t handle = 0;
        if (importSyncobjFd(drmFd, acquire.fd, &handle,
                DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_TIMELINE) != 0 ||
            handle == 0) {
            const int savedErrno = errno;
            error = "cannot import the PipeWire acquire syncobj: ";
            error += std::strerror(savedErrno);
            return false;
        }
        uint64_t point = timeline->acquire_point;
        // DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT takes an absolute CLOCK_MONOTONIC
        // deadline, not a relative timeout.
        struct timespec now{};
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            drmSyncobjDestroy(drmFd, handle);
            error = "cannot read the monotonic clock for PipeWire sync";
            return false;
        }
        const int64_t deadlineNs =
            static_cast<int64_t>(now.tv_sec) * 1'000'000'000LL +
            now.tv_nsec + 5'000'000'000LL;
        const int result = drmSyncobjTimelineWait(
            drmFd, &handle, &point, 1, deadlineNs,
            DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, nullptr);
        const int savedErrno = errno;
        drmSyncobjDestroy(drmFd, handle);
        if (result != 0) {
            error = "PipeWire acquire timeline wait failed: ";
            error += std::strerror(savedErrno);
            return false;
        }
        return true;
#else
        error = "explicit PipeWire sync is not supported in this build";
        return false;
#endif
    }

    bool signalExplicitRelease(spa_buffer* buffer, std::string& error)
    {
        auto* timeline = findSyncTimeline(buffer);
        if (!timeline || timeline->release_point == 0)
            return true;
        const bool hasReleaseFeature = spa_buffer_has_meta_features(
            buffer, SPA_META_SyncTimeline,
            SPA_META_FEATURE_SYNC_TIMELINE_RELEASE);
        const bool unscheduled = SPA_FLAG_IS_SET(
            timeline->flags, SPA_META_SYNC_TIMELINE_UNSCHEDULED_RELEASE);
        if (hasReleaseFeature) {
            // Promise the producer that we will signal the release point.
            SPA_FLAG_CLEAR(timeline->flags,
                SPA_META_SYNC_TIMELINE_UNSCHEDULED_RELEASE);
        } else if (unscheduled) {
            // The producer did not negotiate release support and will reuse
            // the buffer as soon as it is queued back.
            return true;
        }
        if (buffer->n_datas < 3) {
            error = "PipeWire explicit sync buffer is missing release syncobj";
            return false;
        }
#ifdef OPENFG_SCALER_HAVE_DRM_SYNCOBJ
        if (!drmSyncSupported || drmFd < 0) {
            error = "PipeWire explicit release sync has no DRM syncobj device";
            return false;
        }
        const spa_data& release = buffer->datas[buffer->n_datas - 1];
        if (release.type != SPA_DATA_SyncObj || release.fd < 0) {
            error = "PipeWire explicit release syncobj is missing";
            return false;
        }
        uint32_t handle = 0;
        if (importSyncobjFd(drmFd, release.fd, &handle,
                DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_TIMELINE) != 0 ||
            handle == 0) {
            error = "cannot import the PipeWire release syncobj: ";
            error += std::strerror(errno);
            return false;
        }
        uint64_t point = timeline->release_point;
        const int result = drmSyncobjTimelineSignal(
            drmFd, &handle, &point, 1);
        const int savedErrno = errno;
        drmSyncobjDestroy(drmFd, handle);
        if (result != 0) {
            error = "PipeWire release timeline signal failed: ";
            error += std::strerror(savedErrno);
            return false;
        }
        return true;
#else
        error = "explicit PipeWire sync is not supported in this build";
        return false;
#endif
    }

    bool returnBuffer(pw_buffer* buffer, std::string& error)
    {
        if (!buffer)
            return true;
        const bool released = signalExplicitRelease(buffer->buffer, error);
        pw_stream_queue_buffer(stream, buffer);
        return released;
    }

    void returnBufferNoWait(pw_buffer* buffer)
    {
        if (!buffer)
            return;
        std::string releaseError;
        if (!returnBuffer(buffer, releaseError) && !releaseError.empty())
            std::cerr << "openfg-scaler: " << releaseError << "\n";
    }

    static void onStateChanged(
        void* data,
        pw_stream_state,
        pw_stream_state state,
        const char* message
    ) {
        auto* self = static_cast<Impl*>(data);
        if (state == PW_STREAM_STATE_ERROR)
            self->fail(message && *message
                ? message : "PipeWire stream error");
    }

    static void onParamChanged(
        void* data,
        uint32_t id,
        const spa_pod* param
    ) {
        auto* self = static_cast<Impl*>(data);
        if (id != SPA_PARAM_Format || !param)
            return;

        spa_video_info_raw info{};
        if (spa_format_video_raw_parse(param, &info) < 0) {
            self->fail("cannot parse the PipeWire video format");
            return;
        }
        const auto format = toVulkan(info.format);
        if (!format) {
            self->fail("unsupported PipeWire format " +
                std::to_string(info.format));
            return;
        }
        if (info.size.width == 0 || info.size.height == 0) {
            self->fail("PipeWire negotiated an empty frame");
            return;
        }

        // PipeWire delegates modifier fixation to the client. Until we answer
        // with a single fixated modifier, the producer allocates an ambiguous
        // layout and DMA-BUF frames are unreadable.
        const spa_pod_prop* modifierProperty = spa_pod_find_prop(
            param, nullptr, SPA_FORMAT_VIDEO_modifier);
        if (modifierProperty &&
            (modifierProperty->flags & SPA_POD_PROP_FLAG_DONT_FIXATE)) {
            uint64_t chosen = 0;
            bool haveValue = false;
            bool haveLinear = false;
            const uint32_t count = SPA_POD_CHOICE_N_VALUES(
                &modifierProperty->value);
            const auto* values = static_cast<const int64_t*>(
                SPA_POD_CHOICE_VALUES(&modifierProperty->value));
            for (uint32_t index = 0; index < count; index++) {
                if (values[index] == 0)
                    haveLinear = true;
                if (!haveValue && values[index] != 0)
                    chosen = static_cast<uint64_t>(values[index]);
                if (values[index] != 0)
                    haveValue = true;
            }
            if (haveLinear)
                chosen = 0;

            spa_video_info_raw fixed = info;
            fixed.modifier = chosen;
            fixed.flags = (info.flags &
                ~SPA_VIDEO_FLAG_MODIFIER_FIXATION_REQUIRED) |
                SPA_VIDEO_FLAG_MODIFIER;
            uint8_t buffer[1024];
            spa_pod_builder builder =
                SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
            const spa_pod* params[] = {
                spa_format_video_raw_build(
                    &builder, SPA_PARAM_EnumFormat, &fixed)
            };
            std::cout << "pipewire fixate: modifier=0x" << std::hex << chosen
                      << std::dec << "\n";
            pw_stream_update_params(self->stream, params, 1);
            return;
        }

        std::lock_guard lock{self->mutex};
        if (!self->buffersAnnounced) {
            const bool dmaBuf = info.flags & SPA_VIDEO_FLAG_MODIFIER;
            const int stride = static_cast<int>(info.size.width * 4);
            const int dataSize = stride * static_cast<int>(info.size.height);
            uint8_t buffer[2048];
            spa_pod_builder builder =
                SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
            const int dataTypes = dmaBuf
                ? (1 << SPA_DATA_DmaBuf)
                : ((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr));
            std::vector<const spa_pod*> params;
            if (dmaBuf && self->drmSyncSupported) {
                spa_pod_frame frame;
                spa_pod_builder_push_object(&builder, &frame,
                    SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers);
                spa_pod_builder_add(&builder,
                    SPA_PARAM_BUFFERS_buffers,
                        SPA_POD_CHOICE_RANGE_Int(8, 2, 8),
                    SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(3),
                    SPA_PARAM_BUFFERS_size, SPA_POD_Int(dataSize),
                    SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride),
                    SPA_PARAM_BUFFERS_dataType,
                        SPA_POD_CHOICE_FLAGS_Int(dataTypes),
                    0);
                spa_pod_builder_prop(&builder,
                    SPA_PARAM_BUFFERS_metaType, SPA_POD_PROP_FLAG_MANDATORY);
                spa_pod_builder_int(&builder,
                    1 << SPA_META_SyncTimeline);
                params.push_back(static_cast<const spa_pod*>(
                    spa_pod_builder_pop(&builder, &frame)));

                spa_pod_builder_push_object(&builder, &frame,
                    SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta);
                spa_pod_builder_add(&builder,
                    SPA_PARAM_META_type, SPA_POD_Id(SPA_META_SyncTimeline),
                    SPA_PARAM_META_size,
                        SPA_POD_Int(sizeof(spa_meta_sync_timeline)),
                    0);
                spa_pod_builder_prop(&builder, SPA_PARAM_META_features,
                    SPA_POD_PROP_FLAG_DROP);
                spa_pod_builder_int(&builder,
                    SPA_META_FEATURE_SYNC_TIMELINE_RELEASE);
                params.push_back(static_cast<const spa_pod*>(
                    spa_pod_builder_pop(&builder, &frame)));
            }
            // Fallback layout for producers without SyncTimeline support.
            params.push_back(static_cast<const spa_pod*>(
                spa_pod_builder_add_object(
                    &builder,
                    SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
                    SPA_PARAM_BUFFERS_buffers,
                        SPA_POD_CHOICE_RANGE_Int(8, 2, 8),
                    SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
                    SPA_PARAM_BUFFERS_size, SPA_POD_Int(dataSize),
                    SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride),
                    SPA_PARAM_BUFFERS_dataType,
                        SPA_POD_CHOICE_FLAGS_Int(dataTypes))));
            pw_stream_update_params(self->stream, params.data(),
                static_cast<uint32_t>(params.size()));
            self->buffersAnnounced = true;
        }
        if (self->formatReady) {
            if (*format != self->format ||
                info.size.width != self->extent.width ||
                info.size.height != self->extent.height)
                self->fail("PipeWire changed the capture format mid-stream");
            return;
        }
        self->format = *format;
        self->extent = vk::Extent2D{
            info.size.width,
            info.size.height
        };
        self->modifier = info.modifier;
        self->spaFormat = info.format;
        std::cout << "pipewire format: modifier=0x" << std::hex << info.modifier
                  << std::dec << " flags=0x" << std::hex << info.flags
                  << std::dec << " spa_format=" << info.format << "\n";
        if (self->cropSet) {
            if (self->crop.extent.width == 0 ||
                self->crop.extent.height == 0 ||
                self->crop.offset.x < 0 || self->crop.offset.y < 0 ||
                static_cast<uint32_t>(self->crop.offset.x) +
                        self->crop.extent.width > info.size.width ||
                static_cast<uint32_t>(self->crop.offset.y) +
                        self->crop.extent.height > info.size.height) {
                self->fail("the crop rectangle is outside the capture");
                return;
            }
            self->captureExtent = self->crop.extent;
        } else {
            self->captureExtent = vk::Extent2D{
                info.size.width,
                info.size.height
            };
        }
        self->description = "pipewire " + self->capture + " " +
            formatName(info.format) + " " +
            std::to_string(info.size.width) + "x" +
            std::to_string(info.size.height);
        if (self->cropSet)
            self->description += " crop " +
                std::to_string(self->captureExtent.width) + "x" +
                std::to_string(self->captureExtent.height) + "+" +
                std::to_string(self->crop.offset.x) + "+" +
                std::to_string(self->crop.offset.y);
        self->formatReady = true;
        self->condition.notify_all();
    }

    static void onProcess(void* data)
    {
        auto* self = static_cast<Impl*>(data);
        if (!self->stream)
            return;
        pw_buffer* buffer = pw_stream_dequeue_buffer(self->stream);
        if (!buffer)
            return;

        {
            std::lock_guard lock{self->mutex};
            if (self->failed || self->stopping) {
                self->returnBufferNoWait(buffer);
                return;
            }
            if (self->queue.size() >= 2) {
                const Queued old = self->queue.front();
                self->queue.pop_front();
                self->returnBufferNoWait(old.buffer);
            }
            // pw_buffer::time uses the stream clock; use the monotonic clock
            // so the presenter can compare it with its own timestamps.
            const uint64_t timestamp = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            self->queue.push_back({ buffer, timestamp });
        }
        self->condition.notify_all();
    }


    std::vector<uint64_t> supportedModifiers() const
    {
        std::vector<uint64_t> result{ 0 };
        for (const auto candidate : {
                 vk::Format::eB8G8R8A8Unorm,
                 vk::Format::eR8G8B8A8Unorm }) {
            vk::DrmFormatModifierPropertiesListEXT list{};
            vk::FormatProperties2 properties{ .pNext = &list };
            runtime.physical.getFormatProperties2(
                candidate, &properties, runtime.dld);
            if (list.drmFormatModifierCount == 0)
                continue;
            std::vector<vk::DrmFormatModifierPropertiesEXT> values(
                list.drmFormatModifierCount);
            list.pDrmFormatModifierProperties = values.data();
            runtime.physical.getFormatProperties2(
                candidate, &properties, runtime.dld);
            for (const auto& value : values) {
                const auto features = value.drmFormatModifierTilingFeatures;
                if (!(features & vk::FormatFeatureFlagBits::eSampledImage) ||
                    !(features & vk::FormatFeatureFlagBits::eTransferSrc))
                    continue;
                if (std::find(result.begin(), result.end(),
                        value.drmFormatModifier) == result.end())
                    result.push_back(value.drmFormatModifier);
            }
        }
        return result;
    }

    spa_pod* buildFormat(spa_pod_builder& builder)
    {
        spa_pod_frame object;
        spa_pod_builder_push_object(&builder, &object,
            SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
        spa_pod_builder_prop(&builder, SPA_FORMAT_mediaType, 0);
        spa_pod_builder_id(&builder, SPA_MEDIA_TYPE_video);
        spa_pod_builder_prop(&builder, SPA_FORMAT_mediaSubtype, 0);
        spa_pod_builder_id(&builder, SPA_MEDIA_SUBTYPE_raw);

        spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_format, 0);
        spa_pod_frame choice;
        spa_pod_builder_push_choice(
            &builder, &choice, SPA_CHOICE_Enum, 0);
        spa_pod_builder_id(&builder, SPA_VIDEO_FORMAT_BGRx);
        spa_pod_builder_id(&builder, SPA_VIDEO_FORMAT_BGRA);
        spa_pod_builder_id(&builder, SPA_VIDEO_FORMAT_RGBx);
        spa_pod_builder_id(&builder, SPA_VIDEO_FORMAT_RGBA);
        spa_pod_builder_pop(&builder, &choice);

        spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_size, 0);
        spa_pod_builder_push_choice(
            &builder, &choice, SPA_CHOICE_Range, 0);
        spa_pod_builder_rectangle(
            &builder, wanted.width, wanted.height);
        spa_pod_builder_rectangle(&builder, 1, 1);
        spa_pod_builder_rectangle(&builder, 8192, 8192);
        spa_pod_builder_pop(&builder, &choice);

        spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_framerate, 0);
        spa_pod_builder_push_choice(
            &builder, &choice, SPA_CHOICE_Range, 0);
        spa_pod_builder_fraction(&builder, 0, 1);
        spa_pod_builder_fraction(&builder, 0, 1);
        spa_pod_builder_fraction(&builder, 240, 1);
        spa_pod_builder_pop(&builder, &choice);

        if (useDmaBuf) {
            // A modifier choice enables DMA-BUF. The producer picks one of
            // the modifiers Vulkan can import for our capture formats.
            spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_modifier,
                SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
            spa_pod_builder_push_choice(
                &builder, &choice, SPA_CHOICE_Enum, 0);
            for (const auto modifier : supportedModifiers())
                spa_pod_builder_long(&builder,
                    static_cast<int64_t>(modifier));
            spa_pod_builder_pop(&builder, &choice);
        }

        return static_cast<spa_pod*>(spa_pod_builder_pop(&builder, &object));
    }

    bool createRing(std::string& error)
    {
        runtime.device->waitIdle(runtime.dld);
        for (auto& image : ring)
            image = {};
        initialized = {};
        nextSlot = 0;

        copyTimeline = {};
        if (runtime.timelineSemaphore) {
            const vk::SemaphoreTypeCreateInfo typeInfo{
                .semaphoreType = vk::SemaphoreType::eTimeline,
                .initialValue = 0
            };
            copyTimeline = runtime.device->createSemaphoreUnique({
                .pNext = &typeInfo
            }, nullptr, runtime.dld);
        }
        for (int slot = 0; slot < 3; ++slot) {
            copyFences[slot] =
                vkutil::createFence(runtime.dld, *runtime.device);
            copyPending[slot] = false;
            pendingBuffers[slot] = {};
        }
        const std::array<uint32_t, 2> sharingFamilies{
            runtime.queueFamily, runtime.computeQueueFamily
        };
        for (auto& image : ring) {
            image.image = vkutil::createImage(
                runtime.dld, *runtime.device, captureExtent, format, 1,
                vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferDst,
                vkutil::ExternalMode::None, vk::ImageLayout::eUndefined,
                asyncGate ? vk::SharingMode::eConcurrent
                          : vk::SharingMode::eExclusive,
                asyncGate ? std::span<const uint32_t>(sharingFamilies)
                          : std::span<const uint32_t>{});
            if (!image.image) {
                error = "cannot create the PipeWire capture image";
                return false;
            }
            const auto requirements =
                runtime.device->getImageMemoryRequirements(
                    *image.image, runtime.dld);
            image.memory = vkutil::allocateMemory(
                runtime.dld, *runtime.device, runtime.physical,
                requirements.size, requirements.memoryTypeBits);
            runtime.device->bindImageMemory(
                *image.image, *image.memory, 0, runtime.dld);
            // A B8G8R8A8 image already samples as logical RGB in shaders;
            // swizzling R/B here would feed BGR into every upscaler/pass.
            image.view = vkutil::createImageView(
                runtime.dld, *runtime.device, *image.image, format, 1);
        }

        commandPool = vkutil::createCommandPool(
            runtime.dld, *runtime.device, runtime.queueFamily, true);
        command = vkutil::createCommandBuffer(
            runtime.dld, *runtime.device, *commandPool);
        fence = vkutil::createFence(runtime.dld, *runtime.device);
        ringReady = true;
        return true;
    }

    bool importDmaBuf(
        const spa_data& data,
        uint32_t offset,
        int32_t stride,
        uint32_t size,
        ImportedImage& imported,
        std::string& error
    ) {
        imported.fd = ::dup(static_cast<int>(data.fd));
        if (imported.fd < 0) {
            error = "cannot duplicate the PipeWire DMA-BUF descriptor";
            return false;
        }

        vk::PhysicalDeviceExternalImageFormatInfo external{
            .handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
        };
        vk::PhysicalDeviceImageDrmFormatModifierInfoEXT modifierInfo{
            .pNext = &external,
            .drmFormatModifier = modifier,
            .sharingMode = vk::SharingMode::eExclusive
        };
        vk::PhysicalDeviceImageFormatInfo2 formatInfo{
            .pNext = &modifierInfo,
            .format = format,
            .type = vk::ImageType::e2D,
            .tiling = vk::ImageTiling::eDrmFormatModifierEXT,
            .usage = vk::ImageUsageFlagBits::eSampled |
                vk::ImageUsageFlagBits::eTransferSrc
        };
        vk::ExternalImageFormatProperties externalProperties;
        vk::ImageFormatProperties2 properties{
            .pNext = &externalProperties
        };
        const auto queryResult = runtime.physical.getImageFormatProperties2(
            &formatInfo, &properties, runtime.dld);
        if (queryResult != vk::Result::eSuccess) {
            error = "the GPU cannot import this DMA-BUF format";
            return false;
        }
        const auto memoryFeatures =
            externalProperties.externalMemoryProperties.externalMemoryFeatures;
        if (!(memoryFeatures & vk::ExternalMemoryFeatureFlagBits::eImportable)) {
            error = "the GPU cannot import DMA-BUF memory for this format";
            return false;
        }

        bool created = false;
        if (modifier != 0) {
            const vk::SubresourceLayout layout{
                .offset = offset,
                .size = size != 0
                    ? size
                    : static_cast<uint64_t>(stride) * extent.height,
                .rowPitch = static_cast<uint64_t>(stride),
                .arrayPitch = 0,
                .depthPitch = 0
            };
            vk::ImageDrmFormatModifierExplicitCreateInfoEXT explicitInfo{
                .drmFormatModifier = modifier,
                .drmFormatModifierPlaneCount = 1,
                .pPlaneLayouts = &layout
            };
            vk::ExternalMemoryImageCreateInfo externalImage{
                .pNext = &explicitInfo,
                .handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
            };
            const vk::ImageCreateInfo info{
                .pNext = &externalImage,
                .imageType = vk::ImageType::e2D,
                .format = format,
                .extent = { extent.width, extent.height, 1 },
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = vk::SampleCountFlagBits::e1,
                .tiling = vk::ImageTiling::eDrmFormatModifierEXT,
                .usage = vk::ImageUsageFlagBits::eSampled |
                    vk::ImageUsageFlagBits::eTransferSrc,
                .sharingMode = vk::SharingMode::eExclusive,
                .initialLayout = vk::ImageLayout::eUndefined
            };
            imported.image = runtime.device->createImageUnique(
                info, nullptr, runtime.dld);
            created = true;
        }

        if (!created) {
            vk::ExternalMemoryImageCreateInfo externalImage{
                .handleTypes = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT
            };
            const vk::ImageCreateInfo info{
                .pNext = &externalImage,
                .imageType = vk::ImageType::e2D,
                .format = format,
                .extent = { extent.width, extent.height, 1 },
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = vk::SampleCountFlagBits::e1,
                .tiling = vk::ImageTiling::eLinear,
                .usage = vk::ImageUsageFlagBits::eSampled |
                    vk::ImageUsageFlagBits::eTransferSrc,
                .sharingMode = vk::SharingMode::eExclusive,
                .initialLayout = vk::ImageLayout::eUndefined
            };
            imported.image = runtime.device->createImageUnique(
                info, nullptr, runtime.dld);
        }

        const auto requirements =
            runtime.device->getImageMemoryRequirements(
                *imported.image, runtime.dld);
        bool allocated = false;
        for (uint32_t type = 0; type < 32; type++) {
            if (!(requirements.memoryTypeBits & (1U << type)))
                continue;
            vk::MemoryDedicatedAllocateInfo dedicated{
                .image = *imported.image
            };
            vk::ImportMemoryFdInfoKHR import{
                .pNext = &dedicated,
                .handleType = vk::ExternalMemoryHandleTypeFlagBits::eDmaBufEXT,
                .fd = imported.fd
            };
            const vk::MemoryAllocateInfo allocation{
                .pNext = &import,
                .allocationSize = requirements.size,
                .memoryTypeIndex = type
            };
            try {
                imported.memory = runtime.device->allocateMemoryUnique(
                    allocation, nullptr, runtime.dld);
                allocated = true;
                break;
            } catch (const vk::SystemError&) {
                continue;
            }
        }
        if (!allocated) {
            error = "cannot import DMA-BUF memory";
            return false;
        }
        runtime.device->bindImageMemory(
            *imported.image, *imported.memory, 0, runtime.dld);
        const auto imageLayout = runtime.device->getImageSubresourceLayout(
            *imported.image, {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .arrayLayer = 0
            }, runtime.dld);
        if (!reportedMode)
            std::cout << "pipewire import: offset=" << imageLayout.offset
                      << " rowPitch=" << imageLayout.rowPitch
                      << " size=" << imageLayout.size
                      << " dmabuf_offset=" << offset
                      << " dmabuf_stride=" << stride << "\n";
        return true;
    }

    void imageBarrier(
        vk::Image image,
        vk::ImageLayout oldLayout,
        vk::ImageLayout newLayout,
        vk::AccessFlags srcAccess,
        vk::AccessFlags dstAccess,
        vk::PipelineStageFlags srcStage,
        vk::PipelineStageFlags dstStage
    ) {
        const vk::ImageMemoryBarrier barrier{
            .srcAccessMask = srcAccess,
            .dstAccessMask = dstAccess,
            .oldLayout = oldLayout,
            .newLayout = newLayout,
            .srcQueueFamilyIndex = vk::QueueFamilyIgnored,
            .dstQueueFamilyIndex = vk::QueueFamilyIgnored,
            .image = image,
            .subresourceRange = {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .levelCount = 1,
                .layerCount = 1
            }
        };
        command->pipelineBarrier(
            srcStage, dstStage, {}, {}, {}, { barrier }, runtime.dld);
    }

    bool ensureStaging(std::string& error)
    {
        if (staging)
            return true;
        stagingSize = static_cast<vk::DeviceSize>(captureExtent.width) *
            captureExtent.height * 4;
        auto [buffer, memory] = vkutil::createBuffer(
            runtime.dld, *runtime.device, runtime.physical,
            vk::BufferUsageFlagBits::eTransferSrc, nullptr,
            static_cast<size_t>(stagingSize));
        staging = std::move(buffer);
        stagingMemory = std::move(memory);
        if (runtime.device->mapMemory(
                *stagingMemory, 0, stagingSize, {}, &stagingMapped,
                runtime.dld) != vk::Result::eSuccess) {
            error = "cannot map the PipeWire staging buffer";
            return false;
        }
        return true;
    }

    bool copySharedMemory(
        const spa_data& data,
        uint32_t offset,
        int32_t stride,
        std::string& error
    ) {
        if (!ensureStaging(error))
            return false;
        const uint32_t rowBytes = captureExtent.width * 4;
        const uint64_t sourceSize = static_cast<uint64_t>(stride) *
            extent.height;

        const uint8_t* source = nullptr;
        bool mapped = false;
        if (data.type == SPA_DATA_MemPtr) {
            source = static_cast<const uint8_t*>(data.data);
            if (source)
                source += offset;
        } else if (data.type == SPA_DATA_MemFd && data.fd >= 0) {
            void* address = ::mmap(nullptr,
                static_cast<size_t>(sourceSize), PROT_READ, MAP_SHARED,
                static_cast<int>(data.fd), 0);
            if (address == MAP_FAILED) {
                error = "cannot map the PipeWire frame";
                return false;
            }
            source = static_cast<const uint8_t*>(address) + offset;
            mapped = true;
        }
        if (!source) {
            error = "PipeWire provided no readable frame data";
            return false;
        }

        auto* destination = static_cast<uint8_t*>(stagingMapped);
        const size_t sourceX = static_cast<size_t>(crop.offset.x) * 4;
        for (uint32_t y = 0; y < captureExtent.height; y++) {
            const size_t sourceY = static_cast<size_t>(
                crop.offset.y + static_cast<int32_t>(y));
            std::memcpy(destination + static_cast<size_t>(y) * rowBytes,
                source + sourceY * stride + sourceX, rowBytes);
        }
        if (!recordInputPath.empty()) {
            recordInput.write(reinterpret_cast<const char*>(destination),
                static_cast<std::streamsize>(
                    static_cast<size_t>(rowBytes) * captureExtent.height));
            recordedFrames++;
        }
        if (mapped)
            ::munmap(const_cast<uint8_t*>(source - offset),
                static_cast<size_t>(sourceSize));
        return true;
    }

    ImportedImage* cachedImage(
        const spa_buffer* buffer,
        const spa_data& data,
        uint32_t offset,
        int32_t stride,
        uint32_t size,
        std::string& error
    ) {
        auto& cached = imports[buffer];
        if (cached.image &&
            cached.fd == static_cast<int>(data.fd) &&
            cached.offset == offset &&
            cached.size == size &&
            cached.stride == stride &&
            cached.modifier == modifier &&
            cached.extent == extent &&
            cached.format == format)
            return cached.image.get();

        cached.image = std::make_unique<ImportedImage>();
        if (!importDmaBuf(data, offset, stride, size,
                *cached.image, error)) {
            cached.image.reset();
            return nullptr;
        }
        cached.fd = static_cast<int>(data.fd);
        cached.offset = offset;
        cached.size = size;
        cached.stride = stride;
        cached.modifier = modifier;
        cached.extent = extent;
        cached.format = format;
        return cached.image.get();
    }

    bool copyFrame(Queued& queued, int index, uint64_t timelineValue,
                   bool& retained, std::string& error)
    {
        retained = false;
        spa_buffer* buffer = queued.buffer->buffer;
        if (!buffer || buffer->n_datas == 0) {
            error = "PipeWire provided an empty buffer";
            return false;
        }
        spa_data* selected = nullptr;
        if (!reportedMode) {
            std::cout << "pipewire planes:";
            for (uint32_t plane = 0; plane < buffer->n_datas; plane++)
                std::cout << " [" << plane << "] type="
                          << buffer->datas[plane].type
                          << " fd=" << buffer->datas[plane].fd
                          << " flags=0x" << std::hex
                          << buffer->datas[plane].flags << std::dec;
            std::cout << " metas=" << buffer->n_metas << "\n";
        }
        for (uint32_t plane = 0; plane < buffer->n_datas; plane++) {
            auto& candidate = buffer->datas[plane];
            if (candidate.type == SPA_DATA_DmaBuf ||
                candidate.type == SPA_DATA_MemFd ||
                candidate.type == SPA_DATA_MemPtr) {
                selected = &candidate;
                break;
            }
        }
        if (!selected) {
            error = "PipeWire provided no readable image plane";
            return false;
        }
        spa_data& data = *selected;
        const int32_t stride = data.chunk && data.chunk->stride > 0
            ? data.chunk->stride
            : static_cast<int32_t>(extent.width * 4);
        const uint32_t offset = data.mapoffset +
            (data.chunk ? data.chunk->offset : 0);
        const uint32_t size = data.chunk && data.chunk->size != 0
            ? data.chunk->size
            : static_cast<uint32_t>(stride) * extent.height;

        ImportedImage* imported = nullptr;
        bool isDmaBuf = false;
        if (data.type == SPA_DATA_DmaBuf && data.fd >= 0) {
            if (!recordInputPath.empty()) {
                error = "record-input requires --no-dmabuf";
                return false;
            }
            imported = cachedImage(
                buffer, data, offset, stride, size, error);
            if (!imported)
                return false;
            isDmaBuf = true;
        } else if (!copySharedMemory(data, offset, stride, error)) {
            return false;
        }
        if (isDmaBuf && !waitExplicitAcquire(buffer, error))
            return false;
        if (!reportedMode) {
            std::cout << "capture: " << (isDmaBuf ? "DMA-BUF" : "shared memory")
                      << " " << extent.width << "x" << extent.height
                      << " " << formatName(spaFormat)
                      << " planes=" << buffer->n_datas
                      << " stride=" << stride
                      << " offset=" << offset
                      << " modifier=0x" << std::hex << modifier
                      << std::dec << "\n";
            reportedMode = true;
        }

        command->reset({}, runtime.dld);
        command->begin(
            { .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit },
            runtime.dld);

        if (isDmaBuf) {
            imageBarrier(*imported->image,
                vk::ImageLayout::eUndefined,
                vk::ImageLayout::eTransferSrcOptimal,
                {}, vk::AccessFlagBits::eTransferRead,
                vk::PipelineStageFlagBits::eTopOfPipe,
                vk::PipelineStageFlagBits::eTransfer);
        } else {
            imageBarrier(*ring[index].image,
                initialized[index]
                    ? vk::ImageLayout::eShaderReadOnlyOptimal
                    : vk::ImageLayout::eUndefined,
                vk::ImageLayout::eTransferDstOptimal,
                initialized[index]
                    ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
                    : vk::AccessFlags{},
                vk::AccessFlagBits::eTransferWrite,
                initialized[index]
                    ? vk::PipelineStageFlagBits::eComputeShader
                    : vk::PipelineStageFlagBits::eTopOfPipe,
                vk::PipelineStageFlagBits::eTransfer);
            const vk::BufferImageCopy copy{
                .imageSubresource = {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .mipLevel = 0,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                },
                .imageExtent = {
                    captureExtent.width,
                    captureExtent.height,
                    1
                }
            };
            command->copyBufferToImage(*staging,
                *ring[index].image,
                vk::ImageLayout::eTransferDstOptimal, { copy },
                runtime.dld);
        }

        if (isDmaBuf) {
            imageBarrier(*ring[index].image,
                initialized[index]
                    ? vk::ImageLayout::eShaderReadOnlyOptimal
                    : vk::ImageLayout::eUndefined,
                vk::ImageLayout::eTransferDstOptimal,
                initialized[index]
                    ? vk::AccessFlags{vk::AccessFlagBits::eShaderRead}
                    : vk::AccessFlags{},
                vk::AccessFlagBits::eTransferWrite,
                initialized[index]
                    ? vk::PipelineStageFlagBits::eComputeShader
                    : vk::PipelineStageFlagBits::eTopOfPipe,
                vk::PipelineStageFlagBits::eTransfer);

            const vk::ImageCopy copy{
                .srcSubresource = {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .mipLevel = 0,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                },
                .srcOffset = {
                    static_cast<int32_t>(crop.offset.x),
                    static_cast<int32_t>(crop.offset.y),
                    0
                },
                .dstSubresource = {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .mipLevel = 0,
                    .baseArrayLayer = 0,
                    .layerCount = 1
                },
                .extent = {
                    captureExtent.width,
                    captureExtent.height,
                    1
                }
            };
            command->copyImage(*imported->image,
                vk::ImageLayout::eTransferSrcOptimal,
                *ring[index].image,
                vk::ImageLayout::eTransferDstOptimal, { copy },
                runtime.dld);
        }

        imageBarrier(*ring[index].image,
            vk::ImageLayout::eTransferDstOptimal,
            vk::ImageLayout::eShaderReadOnlyOptimal,
            vk::AccessFlagBits::eTransferWrite,
            vk::AccessFlagBits::eShaderRead,
            vk::PipelineStageFlagBits::eTransfer,
            vk::PipelineStageFlagBits::eComputeShader);
        command->end(runtime.dld);

        if (isDmaBuf && copyTimeline) {
            // Pipeline the DMA-BUF copy. The PipeWire buffer stays checked
            // out until the copy fence completes, then gets returned to the
            // producer; the upscaler/presenter waits on copyTimeline instead
            // of the main thread blocking on the copy fence.
            runtime.device->resetFences(*copyFences[index], runtime.dld);
            vk::TimelineSemaphoreSubmitInfo timelineInfo{};
            uint64_t signalValue = timelineValue;
            timelineInfo.signalSemaphoreValueCount = 1;
            timelineInfo.pSignalSemaphoreValues = &signalValue;
            const vk::SubmitInfo submitInfo{
                .pNext = &timelineInfo,
                .commandBufferCount = 1,
                .pCommandBuffers = &*command,
                .signalSemaphoreCount = 1,
                .pSignalSemaphores = &*copyTimeline
            };
            runtime.queue.submit(submitInfo, *copyFences[index], runtime.dld);
            copyPending[index] = true;
            pendingBuffers[index].buffer = queued.buffer;
            retained = true;
            initialized[index] = true;
            return true;
        }

        runtime.device->resetFences(*fence, runtime.dld);
        const vk::SubmitInfo submitInfo{
            .commandBufferCount = 1,
            .pCommandBuffers = &*command
        };
        runtime.queue.submit(submitInfo, *fence, runtime.dld);
        const auto result = runtime.device->waitForFences(
            *fence, true, UINT64_MAX, runtime.dld);
        if (result != vk::Result::eSuccess) {
            error = "PipeWire capture fence wait failed";
            return false;
        }
        initialized[index] = true;
        return true;
    }

    bool reapSlot(int index, bool wait, std::string& error)
    {
        if (!copyPending[index])
            return true;
        if (!wait) {
            const auto status = runtime.device->getFenceStatus(
                *copyFences[index], runtime.dld);
            if (status == vk::Result::eNotReady)
                return true;
            if (status != vk::Result::eSuccess) {
                error = "PipeWire copy fence status failed";
                return false;
            }
        } else {
            if (runtime.device->waitForFences(
                    *copyFences[index], true, UINT64_MAX,
                    runtime.dld) != vk::Result::eSuccess) {
                error = "PipeWire copy fence wait failed";
                return false;
            }
        }
        copyPending[index] = false;
        if (pendingBuffers[index].buffer) {
            pw_buffer* buffer = pendingBuffers[index].buffer;
            pendingBuffers[index].buffer = nullptr;
            if (!returnBuffer(buffer, error))
                return false;
        }
        return true;
    }

    void reapCompletedBuffers()
    {
        for (int index = 0; index < 3; ++index) {
            if (!copyPending[index])
                continue;
            std::string ignored;
            (void)reapSlot(index, false, ignored);
        }
    }

    bool start(std::string& error)
    {
        if (forgetToken)
            openfg::scaler::forgetToken(capture);
        else
            portal.restoreToken = openfg::scaler::loadToken(capture);
        if (!portal.open(error))
            return false;
        if (!portal.createSession(error))
            return false;
        if (!portal.selectSources(capture == "window", error))
            return false;
        if (!portal.start(error))
            return false;
        saveToken(capture, portal.restoreToken);
        if (portal.node == 0) {
            error = "the portal returned no PipeWire node";
            return false;
        }

        int remote = -1;
        if (!portal.openRemote(remote, error))
            return false;

        if (useDmaBuf)
            openDrmSyncDevice();
        pw_init(nullptr, nullptr);
        pipewireInitialized = true;
        loop = pw_thread_loop_new("openfg-capture", nullptr);
        if (!loop) {
            error = "cannot create the PipeWire thread loop";
            ::close(remote);
            return false;
        }

        pw_thread_loop_lock(loop);
        context = pw_context_new(pw_thread_loop_get_loop(loop), nullptr, 0);
        if (!context) {
            pw_thread_loop_unlock(loop);
            error = "cannot create the PipeWire context";
            ::close(remote);
            return false;
        }
        core = pw_context_connect_fd(context, remote, nullptr, 0);
        if (!core) {
            pw_thread_loop_unlock(loop);
            error = "cannot connect to the portal PipeWire remote";
            return false;
        }

        pw_properties* properties = pw_properties_new(
            PW_KEY_MEDIA_TYPE, "Video",
            PW_KEY_MEDIA_CATEGORY, "Capture",
            PW_KEY_MEDIA_ROLE, "Screen",
            PW_KEY_APP_NAME, "openfg-scaler",
            nullptr);
        stream = pw_stream_new(core, "openfg-scaler", properties);
        if (!stream) {
            pw_thread_loop_unlock(loop);
            error = "cannot create the PipeWire stream";
            return false;
        }

        events = {};
        events.version = PW_VERSION_STREAM_EVENTS;
        events.state_changed = &Impl::onStateChanged;
        events.param_changed = &Impl::onParamChanged;
        events.process = &Impl::onProcess;
        pw_stream_add_listener(stream, &hook, &events, this);

        uint8_t podBuffer[8192];
        spa_pod_builder builder =
            SPA_POD_BUILDER_INIT(podBuffer, sizeof(podBuffer));
        const spa_pod* params[] = { buildFormat(builder) };
        const int connectResult = pw_stream_connect(
            stream, PW_DIRECTION_INPUT, portal.node,
            static_cast<pw_stream_flags>(
                PW_STREAM_FLAG_AUTOCONNECT |
                PW_STREAM_FLAG_MAP_BUFFERS),
            params, 1);
        pw_thread_loop_unlock(loop);
        if (connectResult < 0) {
            error = "cannot connect the PipeWire capture stream";
            return false;
        }
        if (pw_thread_loop_start(loop) < 0) {
            error = "cannot start the PipeWire capture loop";
            return false;
        }

        std::unique_lock lock{mutex};
        if (!condition.wait_for(lock, std::chrono::seconds(15), [this] {
                return formatReady || failed || stopping;
            })) {
            error = "timed out waiting for the PipeWire stream format";
            return false;
        }
        if (failed) {
            error = this->error;
            return false;
        }
        if (!formatReady) {
            error = "the PipeWire stream did not negotiate a format";
            return false;
        }
        lock.unlock();

        if (!createRing(error))
            return false;
        return true;
    }

    void stop()
    {
        {
            std::lock_guard lock{mutex};
            if (stopping)
                return;
            stopping = true;
            condition.notify_all();
        }
        if (loop)
            pw_thread_loop_stop(loop);
        // Finish any pipelined DMA-BUF copies and return all checked-out
        // buffers (signaling their release points) before the stream and its
        // buffers are destroyed.
        for (int slot = 0; slot < 3; ++slot) {
            if (!copyPending[slot])
                continue;
            std::string releaseError;
            if (!reapSlot(slot, true, releaseError) &&
                !releaseError.empty())
                std::cerr << "openfg-scaler: " << releaseError << "\n";
        }
        {
            std::lock_guard lock{mutex};
            while (!queue.empty()) {
                const Queued old = queue.front();
                queue.pop_front();
                returnBufferNoWait(old.buffer);
            }
        }
        if (stream) {
            pw_stream_disconnect(stream);
            pw_stream_destroy(stream);
            stream = nullptr;
        }
        if (context) {
            pw_context_destroy(context);
            context = nullptr;
            core = nullptr;
        }
        if (loop) {
            pw_thread_loop_destroy(loop);
            loop = nullptr;
        }
        if (pipewireInitialized) {
            pw_deinit();
            pipewireInitialized = false;
        }
        portal.close();
        runtime.device->waitIdle(runtime.dld);
        imports.clear();
        if (recordInput.is_open()) {
            recordInput.flush();
            recordInput.close();
            if (recordClock.is_open()) {
                recordClock.flush();
                recordClock.close();
            }
            std::cout << "recorded " << recordedFrames
                      << " input frame(s) to " << recordInputPath << "\n";
        }

        if (stagingMapped) {
            runtime.device->unmapMemory(*stagingMemory, runtime.dld);
            stagingMapped = nullptr;
        }
        staging = {};
        stagingMemory = {};
        fence = {};
        command = {};
        commandPool = {};
        copyTimeline = {};
        for (int slot = 0; slot < 3; ++slot) {
            copyFences[slot] = {};
            copyPending[slot] = false;
            pendingBuffers[slot] = {};
        }
        if (drmFd >= 0) {
            ::close(drmFd);
            drmFd = -1;
        }
        drmSyncSupported = false;
        for (auto& image : ring)
            image = {};
        ringReady = false;
        formatReady = false;
    }

    bool next(Frame& frame, std::string& error)
    {
        reapCompletedBuffers();
        Queued queued;
        {
            std::unique_lock lock{mutex};
            if (!condition.wait_for(lock, std::chrono::seconds(5), [this] {
                    return failed || stopping || !queue.empty();
                })) {
                error = "timed out waiting for a PipeWire frame";
                return false;
            }
            if (failed) {
                error = this->error;
                return false;
            }
            if (queue.empty()) {
                error = "PipeWire capture stopped";
                return false;
            }
            queued = queue.front();
            queue.pop_front();
        }

        if (!ringReady) {
            std::string releaseError;
            if (!returnBuffer(queued.buffer, releaseError) &&
                !releaseError.empty())
                std::cerr << "openfg-scaler: " << releaseError << "\n";
            error = "the PipeWire capture ring is not ready";
            return false;
        }

        const int index = nextSlot;
        nextSlot = (nextSlot + 1) % 3;
        const uint64_t nextSequence = sequence + 1;

        if (!reapSlot(index, true, error)) {
            std::string releaseError;
            if (!returnBuffer(queued.buffer, releaseError) &&
                !releaseError.empty())
                std::cerr << "openfg-scaler: " << releaseError << "\n";
            return false;
        }
        bool retained = false;
        if (!copyFrame(queued, index, nextSequence, retained, error)) {
            if (!retained) {
                std::string releaseError;
                if (!returnBuffer(queued.buffer, releaseError) &&
                    !releaseError.empty())
                    std::cerr << "openfg-scaler: " << releaseError << "\n";
            }
            return false;
        }
        if (!retained) {
            std::string releaseError;
            if (!returnBuffer(queued.buffer, releaseError) &&
                !releaseError.empty()) {
                error = releaseError;
                return false;
            }
        }

        frame.image = *ring[index].image;
        frame.view = *ring[index].view;
        frame.extent = captureExtent;
        frame.format = format;
        frame.sequence = nextSequence;
        frame.timestampNs = queued.timestamp;
        if (retained && copyTimeline) {
            frame.readySemaphore = *copyTimeline;
            frame.readyValue = nextSequence;
            if (asyncGate) {
                frame.gateSemaphore = *copyTimeline;
                frame.gateValue = nextSequence;
            } else {
                frame.gateSemaphore = {};
                frame.gateValue = 0;
            }
        } else {
            frame.readySemaphore = {};
            frame.readyValue = 0;
            frame.gateSemaphore = {};
            frame.gateValue = 0;
        }
        if (recordClock.is_open())
            recordClock << frame.timestampNs << '\n';
        sequence = nextSequence;
        return true;
    }
};

PipeWireSource::PipeWireSource(
    Runtime& runtime,
    vk::Extent2D wanted,
    std::string capture,
    vk::Rect2D crop,
    bool cropSet,
    bool useDmaBuf,
    bool forgetToken,
    bool asyncGate,
    std::string recordInputPath
)
    : impl_{std::make_unique<Impl>(
          runtime, wanted, std::move(capture), crop, cropSet, useDmaBuf,
          forgetToken, asyncGate, std::move(recordInputPath))}
{
}

PipeWireSource::~PipeWireSource() = default;

bool PipeWireSource::start(std::string& error)
{
    return impl_->start(error);
}

bool PipeWireSource::next(Frame& frame, std::string& error)
{
    return impl_->next(frame, error);
}

void PipeWireSource::stop()
{
    impl_->stop();
}

std::string PipeWireSource::description() const
{
    if (!impl_->description.empty())
        return impl_->description;
    return "pipewire " + impl_->capture;
}

} // namespace openfg::scaler
