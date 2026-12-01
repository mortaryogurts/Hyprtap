#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/config/values/types/FloatValue.hpp>
#include <hyprland/src/config/values/types/IntValue.hpp>
#include <hyprland/src/config/values/types/StringValue.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/helpers/Color.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>

#include "TapDetector.hpp"

#include <linux/input.h>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

extern char** environ;

inline HANDLE PHANDLE = nullptr;

static SP<Config::Values::CStringValue> g_cfgCommand;
static SP<Config::Values::CStringValue> g_cfgDevice;
static SP<Config::Values::CIntValue>    g_cfgFingers;
static SP<Config::Values::CIntValue>    g_cfgTimeoutMs;
static SP<Config::Values::CFloatValue>  g_cfgMovement;

static CHyprSignalListener              g_configListener;

struct SConfig {
    std::mutex       commandMutex;
    std::string      command = "playerctl play-pause";

    std::mutex       deviceMutex;
    std::string      device;

    std::atomic<int>   fingers{4};
    std::atomic<int>   timeoutMs{350};
    std::atomic<float> movement{0.03F};
};

static SConfig g_config;

static constexpr auto SCAN_INTERVAL = std::chrono::seconds(2);

static FourFingerTap::STapConfig tapConfigSnapshot() {
    return FourFingerTap::STapConfig{
        .fingers           = g_config.fingers.load(),
        .timeoutMs         = g_config.timeoutMs.load(),
        .movementTolerance = g_config.movement.load(),
    };
}

static std::string configuredDevice() {
    std::lock_guard<std::mutex> lock(g_config.deviceMutex);
    return g_config.device;
}

static std::string mediaCommand() {
    std::lock_guard<std::mutex> lock(g_config.commandMutex);
    return g_config.command;
}

static void spawnCommand(const std::string& command) {
    if (command.empty())
        return;

    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0)
        return;

    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    const char* const ARGV[] = {"/bin/sh", "-c", command.c_str(), nullptr};
    pid_t             pid    = 0;
    const int         RESULT = posix_spawn(&pid, "/bin/sh", &actions, nullptr, const_cast<char* const*>(ARGV), environ);

    posix_spawn_file_actions_destroy(&actions);

    if (RESULT != 0)
        LOG(Log::ERR, "fourfinger-tap: failed to run '{}': {}", command, std::strerror(RESULT));
}

static void triggerMediaToggle() {
    const auto COMMAND = mediaCommand();
    LOG(Log::INFO, "fourfinger-tap: running '{}'", COMMAND);
    spawnCommand(COMMAND);
}

static std::vector<uint64_t> readBitmap(const std::filesystem::path& path) {
    std::ifstream file(path);
    if (!file)
        return {};

    std::vector<uint64_t> words;
    std::string           word;
    while (file >> word) {
        try {
            words.emplace_back(std::stoull(word, nullptr, 16));
        } catch (...) { return {}; }
    }

    return words;
}

// sysfs prints bitmaps highest word first, e.g. "e520 10000 0 0 0 0".
static bool bitmapHas(const std::vector<uint64_t>& bitmap, unsigned bit) {
    const auto WORD_FROM_END = bit / 64;
    if (bitmap.size() <= WORD_FROM_END)
        return false;

    return (bitmap[bitmap.size() - 1 - WORD_FROM_END] >> (bit % 64)) & 1;
}

static bool isTouchpad(const std::filesystem::path& node) {
    const auto SYSFS = std::filesystem::path{"/sys/class/input"} / node.filename() / "device";
    const auto PROPS = readBitmap(SYSFS / "properties");
    if (!bitmapHas(PROPS, INPUT_PROP_POINTER) || bitmapHas(PROPS, INPUT_PROP_DIRECT))
        return false; // touchscreens are INPUT_PROP_DIRECT, everything else is not a trackpad

    const auto ABS = readBitmap(SYSFS / "capabilities" / "abs");
    if (!bitmapHas(ABS, ABS_MT_POSITION_X) || !bitmapHas(ABS, ABS_MT_POSITION_Y))
        return false;

    const auto KEYS = readBitmap(SYSFS / "capabilities" / "key");
    return bitmapHas(KEYS, BTN_TOUCH);
}

class CTapListener {
  public:
    ~CTapListener() {
        stop();
    }

    bool start();
    void stop();

    size_t initialDeviceCount() const;

  private:
    struct SDevice {
        std::string                  path;
        int                          fd = -1;
        FourFingerTap::CTapDetector  detector;
    };

    void              threadFunc();
    void              scanDevices();
    void              addDevice(const std::string& path);
    void              readDevice(SDevice& device);
    void              drainStopFD();

    std::thread                           m_thread;
    std::atomic<bool>                     m_stopping{false};
    int                                   m_stopFD = -1;
    std::vector<SP<SDevice>>              m_devices;
    std::set<std::string>                 m_warnedPaths;
    std::chrono::steady_clock::time_point m_lastScan;
    size_t                                m_initialDeviceCount = 0;
};

bool CTapListener::start() {
    if (m_thread.joinable())
        return true;

    m_stopFD = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (m_stopFD < 0) {
        LOG(Log::ERR, "fourfinger-tap: eventfd() failed: {}", std::strerror(errno));
        return false;
    }

    m_stopping = false;

    // Do the first scan synchronously so PLUGIN_INIT can tell the user immediately
    // if the touchpad is unreadable.
    scanDevices();
    m_initialDeviceCount = m_devices.size();
    m_lastScan           = std::chrono::steady_clock::now();

    try {
        m_thread = std::thread(&CTapListener::threadFunc, this);
    } catch (const std::system_error& e) {
        LOG(Log::ERR, "fourfinger-tap: failed to create listener thread: {}", e.what());
        close(m_stopFD);
        m_stopFD = -1;
        for (const auto& device : m_devices) {
            if (device->fd >= 0)
                close(device->fd);
        }
        m_devices.clear();
        return false;
    }

    return true;
}

size_t CTapListener::initialDeviceCount() const {
    return m_initialDeviceCount;
}

void CTapListener::stop() {
    if (!m_thread.joinable())
        return;

    m_stopping = true;
    const uint64_t ONE = 1;
    (void)!write(m_stopFD, &ONE, sizeof(ONE)); // EAGAIN just means a wakeup is already pending

    m_thread.join();

    if (m_stopFD >= 0) {
        close(m_stopFD);
        m_stopFD = -1;
    }

    for (const auto& device : m_devices) {
        if (device->fd >= 0)
            close(device->fd);
    }

    m_devices.clear();
}

void CTapListener::threadFunc() {
    while (!m_stopping.load()) {
        const auto NOW = std::chrono::steady_clock::now();
        if (NOW - m_lastScan >= SCAN_INTERVAL) {
            scanDevices();
            m_lastScan = NOW;
        }

        std::vector<pollfd> pollFDs;
        pollFDs.reserve(m_devices.size() + 1);
        pollFDs.emplace_back(pollfd{m_stopFD, POLLIN, 0});
        for (const auto& device : m_devices) {
            if (device->fd >= 0)
                pollFDs.emplace_back(pollfd{device->fd, POLLIN, 0});
        }

        const int RESULT = poll(pollFDs.data(), pollFDs.size(), 1000);
        if (RESULT < 0) {
            if (errno == EINTR)
                continue;

            LOG(Log::ERR, "fourfinger-tap: poll() failed: {}", std::strerror(errno));
            break;
        }

        if (m_stopping.load())
            break;

        if (RESULT == 0)
            continue;

        if (pollFDs[0].revents & POLLIN) {
            drainStopFD();
            if (m_stopping.load())
                break;
            m_lastScan = {}; // configuration/device rescan requested
            continue;
        }

        bool deadDevice = false;
        for (size_t i = 0; i < m_devices.size(); ++i) {
            const auto& DEVICE = m_devices[i];
            if (DEVICE->fd < 0 || i + 1 >= pollFDs.size())
                continue;

            const auto REVENTS = pollFDs[i + 1].revents;
            if (REVENTS & POLLIN) {
                readDevice(*DEVICE);
                deadDevice |= DEVICE->fd < 0;
            } else if (REVENTS & (POLLERR | POLLHUP | POLLNVAL)) {
                close(DEVICE->fd);
                DEVICE->fd  = -1;
                deadDevice = true;
            }
        }

        if (deadDevice) {
            std::erase_if(m_devices, [](const auto& device) { return device->fd < 0; });
            m_lastScan = {};
        }
    }
}

void CTapListener::drainStopFD() {
    uint64_t value = 0;
    while (read(m_stopFD, &value, sizeof(value)) > 0) {
        // Drain the eventfd.
    }
}

void CTapListener::scanDevices() {
    std::vector<std::string> candidates;
    const auto               CONFIGURED = configuredDevice();
    if (!CONFIGURED.empty())
        candidates.emplace_back(CONFIGURED);
    else {
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator("/dev/input", error)) {
            if (error)
                break;

            const auto NAME = entry.path().filename().string();
            if (!NAME.starts_with("event"))
                continue;
            if (!isTouchpad(entry.path()))
                continue;

            candidates.emplace_back(entry.path().string());
        }
    }

    for (auto it = m_devices.begin(); it != m_devices.end();) {
        const bool KEPT = (*it)->fd >= 0 && std::ranges::find(candidates, (*it)->path) != candidates.end();
        if (KEPT) {
            ++it;
            continue;
        }

        if ((*it)->fd >= 0)
            close((*it)->fd);

        it = m_devices.erase(it);
    }

    for (const auto& path : candidates) {
        const bool TRACKED = std::ranges::any_of(m_devices, [&path](const auto& device) { return device->path == path && device->fd >= 0; });
        if (TRACKED)
            continue;

        addDevice(path);
    }
}

void CTapListener::addDevice(const std::string& path) {
    const int FD = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (FD < 0) {
        if (!m_warnedPaths.emplace(path).second)
            return;

        if (errno == EACCES || errno == EPERM)
            LOG(Log::WARN,
                "fourfinger-tap: no permission to read {}. Install the udev rule from the README and run 'sudo udevadm trigger --action=change', "
                "or add your user to the 'input' group.",
                path);
        else
            LOG(Log::WARN, "fourfinger-tap: failed to open {}: {}", path, std::strerror(errno));
        return;
    }

    m_warnedPaths.erase(path);

    auto device     = makeShared<SDevice>();
    device->path    = path;
    device->fd      = FD;
    device->detector.setConfigProvider([] { return tapConfigSnapshot(); });
    device->detector.setTapCallback([] { triggerMediaToggle(); });

    if (!device->detector.initFromFd(FD)) {
        LOG(Log::WARN, "fourfinger-tap: {} is not a supported multitouch device", path);
        close(FD);
        return;
    }

    LOG(Log::INFO, "fourfinger-tap: listening on {}", path);
    m_devices.emplace_back(std::move(device));
}

void CTapListener::readDevice(SDevice& device) {
    input_event events[64];
    while (true) {
        const auto BYTES = read(device.fd, events, sizeof(events));
        if (BYTES < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;

            LOG(Log::INFO, "fourfinger-tap: stopping {}: {}", device.path, std::strerror(errno));
            close(device.fd);
            device.fd = -1;
            return;
        }

        if (BYTES == 0)
            return;

        const auto COUNT = static_cast<size_t>(BYTES) / sizeof(input_event);
        for (size_t i = 0; i < COUNT; ++i)
            device.detector.handleEvent(events[i]);
    }
}

static UP<CTapListener> g_listener;

static void refreshConfig() {
    if (!g_cfgCommand || !g_cfgDevice || !g_cfgFingers || !g_cfgTimeoutMs || !g_cfgMovement)
        return;

    {
        std::lock_guard<std::mutex> lock(g_config.commandMutex);
        g_config.command = g_cfgCommand->value();
    }
    {
        std::lock_guard<std::mutex> lock(g_config.deviceMutex);
        g_config.device = g_cfgDevice->value();
    }

    g_config.fingers.store(std::clamp(static_cast<int>(g_cfgFingers->value()), 2, 10));
    g_config.timeoutMs.store(std::clamp(static_cast<int>(g_cfgTimeoutMs->value()), 50, 3000));
    g_config.movement.store(std::clamp(g_cfgMovement->value(), 0.001F, 0.5F));
}

static void notify(const std::string& text, uint64_t timeMs) {
    HyprlandAPI::addNotificationV2(PHANDLE, {
                                                 {"text", text},
                                                 {"time", timeMs},
                                                 {"color", CHyprColor(1.0F, 0.4F, 0.4F, 1.0F)},
                                             });
}

// Hyprland plugins are native code built against a specific Hyprland revision and its
// dependency ABI. Loading a plugin built for another revision can crash the compositor,
// so refuse to start when the compile-time ABI string differs from the running one.
//
// Compute the string from the macros in the headers this plugin was compiled against.
// __hyprland_api_get_client_hash() does the same, but its inline weak symbol can be
// interposed by another plugin that is still mapped, which would hide a mismatch.
static std::string pluginAbiHash() {
    const auto STRIP_PATCH = [](std::string_view version) -> std::string {
        if (!version.contains('.'))
            return std::string{version};
        return std::string{version.substr(0, version.find_last_of('.'))};
    };

    // Keep in sync with __hyprland_api_get_client_hash() in plugins/PluginAPI.hpp.
    return std::string{GIT_COMMIT_HASH} + "_aq_" + STRIP_PATCH(AQUAMARINE_VERSION) + "_hu_" + STRIP_PATCH(HYPRUTILS_VERSION) + "_hg_" + STRIP_PATCH(HYPRGRAPHICS_VERSION) +
           "_hc_" + STRIP_PATCH(HYPRCURSOR_VERSION) + "_hlg_" + STRIP_PATCH(HYPRLANG_VERSION);
}

static bool hyprlandAbiMatches() {
    const char* serverAbi = __hyprland_api_get_hash();
    return serverAbi && pluginAbiHash() == serverAbi;
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    if (!hyprlandAbiMatches()) {
        const std::string PLUGIN_ABI = pluginAbiHash();
        const std::string SERVER_ABI = __hyprland_api_get_hash();
        LOG(Log::ERR, "fourfinger-tap: plugin was built for Hyprland ABI '{}', running ABI is '{}'. Rebuild the plugin.", PLUGIN_ABI, SERVER_ABI);
        notify("fourfinger-tap was built for a different Hyprland version and was not started.\n"
               "Run rebuild.sh from the plugin source directory to rebuild it.\n"
               "Plugin ABI: " + PLUGIN_ABI + "\nHyprland ABI: " + SERVER_ABI,
               20000);
        return {"fourfinger-tap", "Four-finger touchpad tap to play/pause media", "Kanishk", "0.2.1"};
    }

    g_cfgCommand = makeShared<Config::Values::CStringValue>("plugin:fourfinger_tap:command", "Shell command run when a four-finger touchpad tap is detected", "playerctl play-pause");
    g_cfgDevice  = makeShared<Config::Values::CStringValue>("plugin:fourfinger_tap:device", "Touchpad evdev node to listen on. Empty auto-detects touchpads.", "");
    g_cfgFingers = makeShared<Config::Values::CIntValue>("plugin:fourfinger_tap:fingers", "Number of fingers required for the tap", 4,
                                                        Config::Values::SIntValueOptions{.min = 2, .max = 10});
    g_cfgTimeoutMs = makeShared<Config::Values::CIntValue>("plugin:fourfinger_tap:timeout_ms", "Maximum touch sequence duration for a tap, in milliseconds", 350,
                                                           Config::Values::SIntValueOptions{.min = 50, .max = 3000});
    g_cfgMovement  = makeShared<Config::Values::CFloatValue>("plugin:fourfinger_tap:movement", "Maximum finger movement for a tap, as a fraction of the touchpad axis range", 0.03F,
                                                             Config::Values::SFloatValueOptions{.min = 0.001F, .max = 0.5F});

    if (!HyprlandAPI::addConfigValueV2(PHANDLE, g_cfgCommand) || !HyprlandAPI::addConfigValueV2(PHANDLE, g_cfgDevice) ||
        !HyprlandAPI::addConfigValueV2(PHANDLE, g_cfgFingers) || !HyprlandAPI::addConfigValueV2(PHANDLE, g_cfgTimeoutMs) ||
        !HyprlandAPI::addConfigValueV2(PHANDLE, g_cfgMovement)) {
        LOG(Log::ERR, "fourfinger-tap: failed to register plugin config values");
    }

    refreshConfig();

    g_configListener = Event::bus()->m_events.config.reloaded.listen([] { refreshConfig(); });

    g_listener = makeUnique<CTapListener>();
    const bool STARTED = g_listener->start();
    if (!STARTED) {
        LOG(Log::ERR, "fourfinger-tap: failed to start the touchpad listener");
        notify("fourfinger-tap: failed to start the touchpad listener. Check the Hyprland log.", 8000);
    } else if (g_listener->initialDeviceCount() == 0) {
        LOG(Log::WARN, "fourfinger-tap: no readable touchpad found. Install the udev rule from the README, then run "
                       "'sudo udevadm trigger --action=change --subsystem-match=input'.");
        notify("fourfinger-tap: cannot read the touchpad.\nInstall the included udev rule (see README), then run:\n"
               "sudo udevadm trigger --action=change --subsystem-match=input",
               15000);
    }

    return {"fourfinger-tap", "Four-finger touchpad tap to play/pause media", "Kanishk", "0.2.1"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_configListener.reset();

    if (g_listener) {
        g_listener->stop();
        g_listener.reset();
    }

    g_cfgCommand.reset();
    g_cfgDevice.reset();
    g_cfgFingers.reset();
    g_cfgTimeoutMs.reset();
    g_cfgMovement.reset();

    PHANDLE = nullptr;
}
