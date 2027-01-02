/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2027                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#include <sgct/baseviewport.h>
#include <sgct/engine.h>
#include <sgct/clustermanager.h>
#include <sgct/commandline.h>
#include <sgct/error.h>
#include <sgct/fontmanager.h>
#include <sgct/log.h>
#include <sgct/network.h>
#include <sgct/networkmanager.h>
#include <sgct/node.h>
#ifdef SGCT_HAS_OPENXR
#include <sgct/openxr.h>
#endif // SGCT_HAS_OPENXR
#include <sgct/profiling.h>
#include <sgct/shadermanager.h>
#include <sgct/shareddata.h>
#include <sgct/statisticsrenderer.h>
#include <sgct/texturemanager.h>
#include <sgct/version.h>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <limits>
#include <numeric>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <stop_token>
#include <thread>

#ifdef WIN32
#include <glad/glad_wgl.h>
#include <Windows.h>
#else // ^^^^ WIN32 // !WIN32 vvvv
#include <glad/glad.h>
#endif // WIN32

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#ifdef SGCT_HAS_NDI
#include <Processing.NDI.Lib.h>
#endif // SGCT_HAS_NDI

#define Err(code, msg) Error(Error::Component::Engine, code, msg)

namespace sgct {

namespace {
    constexpr bool RunFrameLockCheckThread = true;
    constexpr std::chrono::milliseconds FrameLockTimeout(100);

    // Callback wrappers for GLFW
    std::function<void(Key, Modifier, Action, int, Window*)> gKeyboardCallback = nullptr;
    std::function<void(unsigned int, int, Window*)> gCharCallback = nullptr;
    std::function<void(MouseButton, Modifier, Action, Window*)>
        gMouseButtonCallback = nullptr;
    std::function<void(double, double, Window*)> gMousePosCallback = nullptr;
    std::function<void(double, double, Window*)> gMouseScrollCallback = nullptr;
    std::function<void(std::vector<std::string_view>)> gDropCallback = nullptr;

    // For feedback: Breaks a frame lock wait condition every time interval
    // (FrameLockTimeout) in order to print waiting message.
    void updateFrameLockLoop(std::stop_token stopToken) {
        while (!stopToken.stop_requested()) {
            NetworkManager::notifyAll();
            std::this_thread::sleep_for(FrameLockTimeout);
        }
    }

    void addValue(std::array<double, Engine::Statistics::HistoryLength>& a, double v) {
        std::shift_right(a.begin(), a.end(), 1);
        a[0] = v;
    }

    Window* openXRWindow(const std::vector<std::unique_ptr<Window>>& windows) {
        auto it = std::ranges::find_if(windows, &Window::isOpenXREnabled);
        return it != windows.end() ? it->get() : nullptr;
    }

    Engine::Settings createSettings(config::Cluster cluster, const Configuration& config)
    {
        Engine::Settings res;

        res.capture.nCaptureThreads =
            config.nCaptureThreads.value_or(res.capture.nCaptureThreads);
        res.createDebugContext =
            config.useOpenGLDebugContext.value_or(res.createDebugContext);
        res.capture.capturePath = config.screenshotPath.value_or(res.capture.capturePath);
        res.capture.prefix = config.screenshotPrefix.value_or(res.capture.prefix);
        res.capture.addNodeName =
            config.addNodeNameInScreenshot.value_or(res.capture.addNodeName);
        if (config.omitWindowNameInScreenshot) {
            res.capture.addWindowName = !(*config.omitWindowNameInScreenshot);
        }
        if (config.screenshotRangeBegin || config.screenshotRangeEnd) {
            res.capture.limits = {
                static_cast<uint64_t>(config.screenshotRangeBegin.value_or(0)),
                config.screenshotRangeEnd ?
                    static_cast<uint64_t>(*config.screenshotRangeEnd) :
                    std::numeric_limits<uint64_t>::max()
            };
        }
        res.capture.bitDepth = config.screenshotBitDepth.value_or(res.capture.bitDepth);
        res.printSyncMessage = config.printWaitMessage.value_or(res.printSyncMessage);
        res.syncTimeout = config.waitTimeout.value_or(res.syncTimeout);
        if (cluster.settings) {
            res.useDepthTexture =
                cluster.settings->useDepthTexture.value_or(res.useDepthTexture);
            res.useNormalTexture =
                cluster.settings->useNormalTexture.value_or(res.useNormalTexture);
            res.usePositionTexture =
                cluster.settings->usePositionTexture.value_or(res.usePositionTexture);
        }

        return res;
    }
} // namespace

double Engine::Statistics::dt() const {
    return frametimes.front();
}

double Engine::Statistics::avgDt() const {
    const double accFT = std::accumulate(frametimes.begin(), frametimes.end(), 0.0);
    const int nValues = static_cast<int>(
        std::ranges::count_if(frametimes, [](double d) { return d != 0.0; })
    );
    // The history is not filled in the first frames. The entries that have not been set
    // are 0 and thus do not contribute to the sum
    return nValues > 0 ? accFT / nValues : 0.0;
}

double Engine::Statistics::minDt() const {
    // The entries of the history that have not been set yet are 0 and must be ignored
    double res = std::numeric_limits<double>::max();
    for (double d : frametimes) {
        if (d != 0.0) {
            res = std::min(res, d);
        }
    }
    return res != std::numeric_limits<double>::max() ? res : 0.0;
}

double Engine::Statistics::maxDt() const {
    return std::ranges::max(frametimes);
}

Engine* Engine::_instance = nullptr;

Engine& Engine::instance() {
    if (_instance == nullptr) {
        throw std::logic_error("Using the instance before it was created or set");
    }
    return *_instance;
}

void Engine::create(config::Cluster cluster, Callbacks callbacks,
                    const Configuration& arg)
{
    ZoneScoped;

    if (_instance) {
        throw std::logic_error("Creating the instance when one already existed");
    }

    // (2019-12-02, abock) Unfortunately I couldn't find a better why than using this two
    // phase initialization approach. There are a few callbacks in the second phase that
    // are calling out to client code that (rightly) assumes that the Engine has been
    // created and are calling Engine::instance from they registered callbacks. If this
    // client code is executed from the constructor, the _instance variable has not yet
    // been set and will therefore cause the logic_error in the instance() function
    _instance = new Engine(std::move(cluster), std::move(callbacks), arg);
    _instance->initialize();
}

void Engine::destroy() {
    ZoneScoped;

    delete _instance;
    _instance = nullptr;
}

config::Cluster loadCluster(std::optional<std::filesystem::path> path) {
    ZoneScoped;

    if (path) {
        assert(std::filesystem::exists(*path) && std::filesystem::is_regular_file(*path));
        try {
            Log::Debug(std::format("Parsing config '{}'", path->string()));
            config::Cluster cluster = readConfig(*path);

            Log::Debug("Config file read successfully");
            Log::Info(std::format("Number of nodes: {}", cluster.nodes.size()));

            for (size_t i = 0; i < cluster.nodes.size(); i++) {
                const config::Node& node = cluster.nodes[i];
                Log::Info(std::format(
                    "\tNode ({}) address: {} [{}]", i, node.address, node.port
                ));
            }
            return cluster;
        }
        catch (const std::runtime_error& e) {
            std::cout << e.what() << '\n';
            std::cout << helpMessage() << '\n';
            throw;
        }
        catch (...) {
            std::cout << helpMessage() << '\n';
            throw;
        }
    }
    else {
        return defaultCluster();
    }
}

double time() {
    return glfwGetTime();
}

Engine::Engine(config::Cluster cluster, Callbacks callbacks, const Configuration& config)
    : _preWindowFn(std::move(callbacks.preWindow))
    , _initOpenGLFn(std::move(callbacks.initOpenGL))
    , _preSyncFn(std::move(callbacks.preSync))
    , _postSyncPreDrawFn(std::move(callbacks.postSyncPreDraw))
    , _drawFn(std::move(callbacks.draw))
    , _draw2DFn(std::move(callbacks.draw2D))
    , _postDrawFn(std::move(callbacks.postDraw))
    , _cleanupFn(std::move(callbacks.cleanup))
    , _settings(createSettings(cluster, config))
{
    ZoneScoped;

    SharedData::instance().setEncodeFunction(std::move(callbacks.encode));
    SharedData::instance().setDecodeFunction(std::move(callbacks.decode));

    gKeyboardCallback = std::move(callbacks.keyboard);
    gCharCallback = std::move(callbacks.character);
    gMouseButtonCallback = std::move(callbacks.mouseButton);
    gMousePosCallback = std::move(callbacks.mousePos);
    gMouseScrollCallback = std::move(callbacks.mouseScroll);
    gDropCallback = std::move(callbacks.drop);

    NetworkManager::NetworkMode netMode = NetworkManager::NetworkMode::Remote;
    if (config.isServer) {
        netMode = *config.isServer ?
            NetworkManager::NetworkMode::LocalServer :
            NetworkManager::NetworkMode::LocalClient;
    }
    if (config.logLevel) {
        Log::instance().setNotifyLevel(*config.logLevel);
    }
    if (config.showHelpText) {
        std::cout << helpMessage() << '\n';
        std::exit(0);
    }

    if (config.firmSync) {
        cluster.firmSync = config.firmSync;
    }

    if (cluster.threadAffinity) {
#ifdef WIN32
        SetThreadAffinityMask(GetCurrentThread(), *cluster.threadAffinity);
#else // ^^^^ WIN32 // !WIN32 vvvv
        Log::Error("Using thread affinity on an operating system that is not supported");
#endif // WIN32
    }
    {
        ZoneScopedN("GLFW initialization");

        glfwSetErrorCallback(
            [](int error, const char* desc) {
                throw Err(3010, std::format("GLFW error ({}): {}", error, desc));
            }
        );
        const int res = glfwInit();
        if (res == GLFW_FALSE) {
            throw Err(3000, "Failed to initialize GLFW");
        }
    }

    Log::Info(std::format("SGCT version: {}", Version));

    Log::Debug("Validating cluster configuration");
    config::validateCluster(cluster);

    NetworkManager::create(
        netMode,
        std::move(callbacks.dataTransferDecode),
        std::move(callbacks.dataTransferStatus),
        std::move(callbacks.dataTransferAcknowledge)
    );
    int clusterId = -1;
    // Check in cluster configuration which it is
    if (netMode == NetworkManager::NetworkMode::Remote) {
        Log::Debug("Matching ip address to find node in configuration");

        for (size_t i = 0; i < cluster.nodes.size(); i++) {
            if (NetworkManager::instance().matchesAddress(cluster.nodes[i].address)) {
                clusterId = static_cast<int>(i);
                Log::Debug(std::format("Running in cluster mode as node {}", i));
                break;
            }
        }
    }
    else {
        if (config.nodeId) {
            if (*config.nodeId >= static_cast<int>(cluster.nodes.size())) {
                NetworkManager::destroy();
                throw Err(
                    3001, "Requested node id was not found in the cluster configuration"
                );
            }
            clusterId = *config.nodeId;
            Log::Debug(std::format("Running locally as node {}", clusterId));
        }
        else {
            NetworkManager::destroy();
            throw Err(3002, "When running locally, a node ID needs to be specified");
        }
    }

    if (clusterId < 0) {
        NetworkManager::destroy();
        throw Err(3003, "Computer is not a part of the cluster configuration");
    }

    ClusterManager::create(cluster, clusterId);
    if (config.ignoreSync) {
        ClusterManager::instance().setUseIgnoreSync(*config.ignoreSync);
    }

    NetworkManager::instance().initialize();
}

void Engine::initialize() {
    ZoneScoped;

    {
        int major = 0;
        int minor = 0;
        int release = 0;
        glfwGetVersion(&major, &minor, &release);
        Log::Info(std::format("Using GLFW version {}.{}.{}", major, minor, release));
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);

    const Node& thisNode = ClusterManager::instance().thisNode();
    const std::vector<std::unique_ptr<Window>>& windows = thisNode.windows();

    const bool needsCompatProfile =
        std::ranges::any_of(windows, &Window::needsCompatibilityProfile);

    glfwWindowHint(
        GLFW_OPENGL_PROFILE,
        needsCompatProfile ? GLFW_OPENGL_COMPAT_PROFILE : GLFW_OPENGL_CORE_PROFILE
    );

    if (_settings.createDebugContext) {
        glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GLFW_TRUE);
    }

    if (_preWindowFn) {
        ZoneScopedN("[SGCT] Pre-window creation");
        _preWindowFn();
    }

    for (size_t i = 0; i < windows.size(); i++) {
        ZoneScopedN("Creating Window");

        GLFWwindow* s = (i == 0) ? nullptr : windows[0]->windowHandle();
        const bool isLastWindow = i == windows.size() - 1;
        windows[i]->openWindow(s, isLastWindow);
        gladLoadGL();
#ifdef WIN32
        gladLoadWGL(wglGetCurrentDC());
#endif // WIN32
        TracyGpuContext;

        if (i == 0) {
            int major = 0;
            glGetIntegerv(GL_MAJOR_VERSION, &major);
            int minor = 0;
            glGetIntegerv(GL_MINOR_VERSION, &minor);

            if (major != 4 || minor != 6) {
                throw Err(
                    3007,
                    "Error creating OpenGL context with version 4.6 when initializing "
                    "the engine"
                );
            }
        }
    }

    // Clear directly otherwise junk will be displayed on some OSs (OS X Yosemite)
    glClearColor(0.f, 0.f, 0.f, 0.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (RunFrameLockCheckThread && ClusterManager::instance().numberOfNodes() > 1) {
        _thread = std::jthread(updateFrameLockLoop);
    }

    // Window resolution may have been set by the config. However, it only sets a pending
    // resolution, so it needs to apply it using the same routine as in the end of a frame
    const std::vector<std::unique_ptr<Window>>& wins = thisNode.windows();
    std::ranges::for_each(wins, &Window::updateResolutions);

    // If a single node, skip syncing
    if (ClusterManager::instance().numberOfNodes() == 1) {
        ClusterManager::instance().setUseIgnoreSync(true);
    }

    for (const std::unique_ptr<Window>& window : wins) {
        GLFWwindow* win = window->windowHandle();
        if (gKeyboardCallback) {
            glfwSetKeyCallback(
                win,
                [](GLFWwindow* w, int key, int scancode, int a, int m) {
                    void* sgctWindow = glfwGetWindowUserPointer(w);
                    gKeyboardCallback(
                        Key(key),
                        Modifier(m),
                        Action(a),
                        scancode,
                        reinterpret_cast<Window*>(sgctWindow)
                    );
                }
            );
        }
        if (gMouseButtonCallback) {
            glfwSetMouseButtonCallback(
                win,
                [](GLFWwindow* w, int b, int a, int m) {
                    void* sgctWindow = glfwGetWindowUserPointer(w);
                    gMouseButtonCallback(
                        MouseButton(b),
                        Modifier(m),
                        Action(a),
                        reinterpret_cast<Window*>(sgctWindow)
                    );
                }
            );
        }
        if (gMousePosCallback) {
            glfwSetCursorPosCallback(
                win,
                [](GLFWwindow* w, double xPos, double yPos) {
                    void* sgctWindow = glfwGetWindowUserPointer(w);
                    gMousePosCallback(xPos, yPos, reinterpret_cast<Window*>(sgctWindow));
                }
            );
        }
        if (gCharCallback) {
            glfwSetCharModsCallback(
                win,
                [](GLFWwindow* w, unsigned int ch, int mod) {
                    void* sgctWindow = glfwGetWindowUserPointer(w);
                    gCharCallback(ch, mod, reinterpret_cast<Window*>(sgctWindow));
                }
            );
        }
        if (gMouseScrollCallback) {
            glfwSetScrollCallback(
                win,
                [](GLFWwindow* w, double xOffset, double yOffset) {
                    void* sgctWindow = glfwGetWindowUserPointer(w);
                    gMouseScrollCallback(
                        xOffset,
                        yOffset,
                        reinterpret_cast<Window*>(sgctWindow)
                    );
                }
            );
        }
        if (gDropCallback) {
            glfwSetDropCallback(
                win,
                [](GLFWwindow*, int count, const char** paths) {
                    std::vector<std::string_view> p;
                    p.reserve(count);
                    for (int i = 0; i < count; i++) {
                        p.emplace_back(paths[i]);
                    }
                    gDropCallback(std::move(p));
                }
            );
        }
    }

    // Get OpenGL version from the first window as there has to be one
    GLFWwindow* winHandle = wins[0]->windowHandle();
    const std::array<int, 3> v = {
        glfwGetWindowAttrib(winHandle, GLFW_CONTEXT_VERSION_MAJOR),
        glfwGetWindowAttrib(winHandle, GLFW_CONTEXT_VERSION_MINOR),
        glfwGetWindowAttrib(winHandle, GLFW_CONTEXT_REVISION)
    };
    Log::Info(std::format("OpenGL version {}.{}.{} core profile", v[0], v[1], v[2]));

    std::string vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    Log::Info(std::format("Vendor: {}", vendor));
    std::string renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    Log::Info(std::format("Renderer: {}", renderer));

    Window::makeSharedContextCurrent();

#ifdef SGCT_HAS_NDI
    const bool initializeSuccess = NDIlib_initialize();
    if (!initializeSuccess) {
        Log::Error("Error initializing NDI");
    }
#endif // SGCT_HAS_NDI

    if (_initOpenGLFn) {
        Log::Info("Calling initialization callback");
        ZoneScopedN("[SGCT] OpenGL Initialization");
        GLFWwindow* share = thisNode.windows().front()->windowHandle();
        _initOpenGLFn(share);
    }

    std::ranges::for_each(wins, &Window::initialize);

    updateFrustums();

#ifdef SGCT_HAS_OPENXR
    if (openXRWindow(wins)) {
        openxr::initialize(nearClipPlane(), farClipPlane());
    }
#endif // SGCT_HAS_OPENXR

#ifdef SGCT_HAS_TEXT
#ifdef WIN32
    constexpr std::string_view FontName = "verdanab.ttf";
#else // ^^^^ WIN32 // !WIN32 vvvv
    constexpr std::string_view FontName = "FreeSansBold.ttf";
#endif // WIN32
    text::FontManager::instance().addFont("SGCTFont", std::string(FontName));
#endif // SGCT_HAS_TEXT

    // Init draw buffer resolution
    waitForAllWindowsInSwapGroupToOpen();
    // Init swap group if enabled
    if (thisNode.isUsingSwapGroups()) {
        if (!thisNode.isUsingVSync()) {
            Log::Warning(
                "Swap lock is enabled, but V-Sync is disabled. Without V-Sync, the swap "
                "barrier does not synchronize the buffer swaps with the vertical retrace"
            );
        }
        Window::initNvidiaSwapGroups();
    }

    // Init swap barrier is swap groups are active
    Window::setBarrier(true);
    Window::resetSwapGroupFrameNumber();

    std::ranges::for_each(wins, &Window::initializeContextSpecific);
}

Engine::~Engine() {
    Log::Info("Cleaning up");

    // First check whether we ever created a node for ourselves.  This might have failed
    // if the configuration was illformed
    const ClusterManager& cm = ClusterManager::instance();
    const bool hasNode = cm.thisNodeId() > -1 && cm.thisNodeId() < cm.numberOfNodes();
    if (hasNode) {
        Window::makeSharedContextCurrent();
        if (_cleanupFn) {
            _cleanupFn();
        }
    }

    // We are only clearing the callbacks that might be called asynchronously
    Log::Debug("Clearing callbacks");
    NetworkManager::instance().clearCallbacks();
    gKeyboardCallback = nullptr;
    gMouseButtonCallback = nullptr;
    gMousePosCallback = nullptr;
    gMouseScrollCallback = nullptr;
    gDropCallback = nullptr;

    // The thread has to be finished before the network is destroyed below
    if (_thread.joinable()) {
        Log::Debug("Waiting for frameLock thread to finish");
        _thread.request_stop();
        _thread.join();
        Log::Debug("Done");
    }

    // Deinit window and unbind swapgroups
    // There might not be any thisNode as its creation might have failed
    if (hasNode) {
        const std::vector<std::unique_ptr<Window>>& wins = cm.thisNode().windows();
        std::ranges::for_each(wins, &Window::closeWindow);
    }

#ifdef SGCT_HAS_OPENXR
    if (openxr::isHMDActive()) {
        Log::Debug("Shutting down OpenXR");
        openxr::shutdown();
    }
#endif // SGCT_HAS_OPENXR

    // Close TCP connections
    Log::Debug("Destroying network manager");
    NetworkManager::destroy();

    // Shared contex
    if (hasNode && !cm.thisNode().windows().empty()) {
        Window::makeSharedContextCurrent();
    }

    Log::Debug("Destroying shader manager and internal shaders");
    ShaderManager::destroy();

    _statisticsRenderer = nullptr;

    Log::Debug("Destroying texture manager");
    TextureManager::destroy();

#ifdef SGCT_HAS_TEXT
    Log::Debug("Destroying font manager");
    text::FontManager::destroy();
#endif // SGCT_HAS_TEXT

    // Window specific context
    if (hasNode && !cm.thisNode().windows().empty()) {
        cm.thisNode().windows().front()->makeOpenGLContextCurrent();
    }

    Log::Debug("Destroying shared data");
    SharedData::destroy();

    Log::Debug("Destroying cluster manager");
    ClusterManager::destroy();

    Log::Debug("Terminating glfw");
    // The error callback throws exceptions, which must neither happen in the destructor
    // nor for GLFW functions that are called after the engine was destroyed, for example
    // by sgct::time
    glfwSetErrorCallback(nullptr);
    glfwTerminate();

    Log::Debug("Finished cleaning");

    // The log has to be destroyed last, as logging a message would create it again
    Log::Debug("Destroying message handler");
    Log::destroy();
}

void Engine::terminate() {
    _shouldTerminate = true;
}

void Engine::frameLockPreStage() {
    ZoneScoped;

    NetworkManager& nm = NetworkManager::instance();

    const double ts = glfwGetTime();
    // From server to clients
    using P = std::pair<double, double>;
    std::optional<P> minMax = nm.sync(NetworkManager::SyncMode::SendDataToClients);
    if (minMax) {
        addValue(_statistics.loopTimeMin, minMax->first);
        addValue(_statistics.loopTimeMax, minMax->second);
    }
    if (nm.isComputerServer()) {
        addValue(_statistics.syncTimes, glfwGetTime() - ts);
    }

    // Run only on clients
    if (nm.isComputerServer()) {
        return;
    }

    const ClusterManager& cm = ClusterManager::instance();
    const double t0 = glfwGetTime();
    double nextTimeout = _settings.syncTimeout;
    // The mutex has to be held while checking the condition, as a notification between
    // the check and the wait would be lost otherwise
    std::unique_lock lock(NetworkManager::condMutex);
    while (!cm.ignoreSync() && nm.isRunning() && !nm.isSyncComplete()) {
        NetworkManager::cond.wait_for(lock, std::chrono::seconds(1));

        if (glfwGetTime() - t0 <= 1.0 || nm.isSyncComplete()) {
            continue;
        }

        // More than a second
        const Network& c = nm.syncConnection(0);
        if (_settings.printSyncMessage && !c.isUpdated()) {
            Log::Info(std::format(
                "Waiting for server. frame send {} != recv {}\n\tSwap groups: {}\n\t"
                "Swap barrier: {}\n\tUniversal frame number: {}\n\tSGCT frame number: {}",
                c.sendFrameCurrent(), c.recvFramePrevious(),
                Window::isUsingSwapGroups() ? "enabled" : "disabled",
                Window::isBarrierActive() ? "enabled" : "disabled",
                Window::swapGroupFrameNumber(), _frameCounter
            ));
        }

        // The server can be busy or halted, and continue later. If it is gone instead, the
        // connection closes, which ends this loop
        if (glfwGetTime() - t0 > nextTimeout) {
            Log::Error(std::format(
                "No sync signal from server for {} s. Waiting for it to continue",
                nextTimeout
            ));
            nextTimeout += std::max(_settings.syncTimeout, 1.f);
        }
    }
    lock.unlock();

    // With firm sync, the frame is acknowledged after drawing it in frameLockPostStage
    if (!cm.ignoreSync() && !cm.firmFrameLockSyncStatus()) {
        nm.sync(NetworkManager::SyncMode::Acknowledge);
    }
    addValue(_statistics.syncTimes, glfwGetTime() - t0);

    // Decoding on this thread keeps the shared data unchanged while the frame is drawn
    SharedData::instance().decodeReceivedData();
}

void Engine::frameLockPostStage() {
    ZoneScoped;

    const NetworkManager& nm = NetworkManager::instance();
    const ClusterManager& cm = ClusterManager::instance();
    if (cm.ignoreSync()) {
        return;
    }

    if (!nm.isComputerServer()) {
        if (cm.firmFrameLockSyncStatus()) {
            nm.sync(NetworkManager::SyncMode::Acknowledge);
        }
        return;
    }

    const double t0 = glfwGetTime();
    // The mutex has to be held while checking the condition, as a notification between
    // the check and the wait would be lost otherwise
    std::unique_lock lock(NetworkManager::condMutex);
    while (nm.isRunning() && nm.activeConnectionsCount() > 0 && !nm.isSyncComplete()) {
        NetworkManager::cond.wait_for(lock, std::chrono::seconds(1));

        if (glfwGetTime() - t0 <= 1.0 || nm.isSyncComplete()) {
            continue;
        }
        // More than a second
        for (int i = 0; i < nm.syncConnectionsCount(); i++) {
            if (_settings.printSyncMessage && !nm.connection(i).isUpdated()) {
                Log::Info(std::format(
                    "Waiting for IG {}: send frame {} != recv frame {}\n\tSwap groups: {}"
                    "\n\tSwap barrier: {}\n\tUniversal frame number: {}\n\t"
                    "SGCT frame number: {}", i, nm.connection(i).sendFrameCurrent(),
                    nm.connection(i).recvFrameCurrent(),
                    Window::isUsingSwapGroups() ? "enabled" : "disabled",
                    Window::isBarrierActive() ? "enabled" : "disabled",
                    Window::swapGroupFrameNumber(), _frameCounter
                ));
            }
        }

        // The other nodes continue without the ones that do not answer. The loop ends when
        // their connections are closed
        if (glfwGetTime() - t0 > _settings.syncTimeout) {
            for (int i = 0; i < nm.syncConnectionsCount(); i++) {
                const Network& c = nm.syncConnection(i);
                if (c.isConnected() && !c.isUpdated()) {
                    Log::Error(std::format(
                        "No sync signal from connection {} for {} s. Disconnecting it",
                        c.id(), _settings.syncTimeout
                    ));
                    c.disconnect();
                }
            }
        }
    }

    addValue(_statistics.syncTimes, glfwGetTime() - t0);
}

void Engine::exec() {
    Window::makeSharedContextCurrent();

    // The result of a query is only available once the GPU has executed all commands of
    // the frame. Instead of waiting for it, two sets of queries are used alternately, so
    // that the results of the previous frame can be read while this frame is measured
    std::array<unsigned int, 2> timeQueryBegin = { 0, 0 };
    glCreateQueries(GL_TIMESTAMP, 2, timeQueryBegin.data());
    std::array<unsigned int, 2> timeQueryEnd = { 0, 0 };
    glCreateQueries(GL_TIMESTAMP, 2, timeQueryEnd.data());
    // Whether both queries of a set were started, as the statistics can be toggled
    std::array<bool, 2> hasQueries = { false, false };
    int queryIndex = 0;

    Node& thisNode = ClusterManager::instance().thisNode();
    const std::vector<std::unique_ptr<Window>>& wins = thisNode.windows();
    while (!_shouldTerminate && !thisNode.closeAllWindows() &&
           NetworkManager::instance().isRunning())
    {
        {
            ZoneScopedN("GLFW Poll Events");
            glfwPollEvents();
        }

        Window::makeSharedContextCurrent();

        if (_preSyncFn) [[likely]] {
            ZoneScopedN("[SGCT] PreSync");
            _preSyncFn();
        }

        if (NetworkManager::instance().isComputerServer()) {
            SharedData::instance().encode();
        }
        else if (!NetworkManager::instance().isRunning()) {
            // Exit if not running
            Log::Error("Network disconnected. Exiting");
            break;
        }

        frameLockPreStage();
        std::ranges::for_each(wins, &Window::update);
        Window::makeSharedContextCurrent();

        if (_postSyncPreDrawFn) [[likely]] {
            ZoneScopedN("[SGCT] PostSyncPreDraw");
            _postSyncPreDrawFn();
        }

#ifdef SGCT_HAS_OPENXR
        if (openXRWindow(wins)) {
            ZoneScopedN("[SGCT] OpenXR Update Poses");
            openxr::updatePoses();
        }
#endif // SGCT_HAS_OPENXR

        bool hasBeginQuery = false;
        {
            ZoneScopedN("Statistics update");
            const double startFrameTime = glfwGetTime();
            const double ft = startFrameTime - _statsPrevTimestamp;
            addValue(_statistics.frametimes, ft);
            _statsPrevTimestamp = startFrameTime;

            hasQueries[queryIndex] = false;
            if (_statisticsRenderer) [[unlikely]] {
                glQueryCounter(timeQueryBegin[queryIndex], GL_TIMESTAMP);
                hasBeginQuery = true;
            }
        }

        // Render Viewports / Draw
        std::ranges::for_each(wins, &Window::draw);
        std::ranges::for_each(wins, &Window::renderFBOTexture);

        Window::makeSharedContextCurrent();

        if (_statisticsRenderer) [[unlikely]] {
            ZoneScopedN("glQueryCounter");
            if (hasBeginQuery) {
                glQueryCounter(timeQueryEnd[queryIndex], GL_TIMESTAMP);
                hasQueries[queryIndex] = true;
            }
        }

        if (_postDrawFn) [[likely]] {
            ZoneScopedN("[SGCT] PostDraw");
            _postDrawFn();
        }

#ifdef SGCT_HAS_OPENXR
        if (Window* window = openXRWindow(wins)) {
            ZoneScopedN("[SGCT] OpenXR Submit");
            openxr::copyWindowToHMD(window);
        }
#endif // SGCT_HAS_OPENXR

        if (_statisticsRenderer) [[unlikely]] {
            ZoneScopedN("Statistics Update");
            // Use the queries of the previous frame, whose results are available by now
            // in most cases. If they are not, the value is skipped instead of waiting
            const int previous = 1 - queryIndex;
            GLint done = GL_FALSE;
            if (hasQueries[previous]) {
                glGetQueryObjectiv(
                    timeQueryEnd[previous],
                    GL_QUERY_RESULT_AVAILABLE,
                    &done
                );
            }

            if (done) {
                // Get the query results
                GLuint64 timerStart = 0;
                glGetQueryObjectui64v(
                    timeQueryBegin[previous],
                    GL_QUERY_RESULT,
                    &timerStart
                );
                GLuint64 timerEnd = 0;
                glGetQueryObjectui64v(
                    timeQueryEnd[previous],
                    GL_QUERY_RESULT,
                    &timerEnd
                );

                const double t =
                    static_cast<double>(timerEnd - timerStart) / 1000000000.0;
                addValue(_statistics.drawTimes, t);
            }

            _statisticsRenderer->update();
        }

        // Server will wait for nodes render before swapping
        frameLockPostStage();
        // Swap front and back rendering buffers
        for (const std::unique_ptr<Window>& window : wins) {
            bool shouldTakeScreenshot = _shouldTakeScreenshot;

            // The window might want to opt out of taking screenshots
            shouldTakeScreenshot &= window->shouldTakeScreenshot();

            // If we don't want to take any screenshots anyway, there is no need for any
            // extra work. Same thing if we want to take a screenshot of all windows,
            // meaning that the _takeScreenshotIds list is empty
            if (shouldTakeScreenshot && !_shouldTakeScreenshotIds.empty()) {
                // If the window id is in the list of ids, then we want to take a
                // screenshot. We already checked that `shouldTakeScreenshot` is true in
                // the if statement above
                shouldTakeScreenshot =
                    std::ranges::contains(_shouldTakeScreenshotIds, window->id());
            }
            window->swapBuffers(shouldTakeScreenshot);
        }

        TracyGpuCollect;
        FrameMark;

        std::ranges::for_each(wins, &Window::updateResolutions);

        queryIndex = 1 - queryIndex;

        // For all windows
        _frameCounter++;
        if (_shouldTakeScreenshot) {
            _shotCounter++;
        }
        _shouldTakeScreenshot = false;
    }

    Window::makeSharedContextCurrent();
    glDeleteQueries(2, timeQueryBegin.data());
    glDeleteQueries(2, timeQueryEnd.data());
}

bool Engine::isServer() const {
    return NetworkManager::instance().isComputerServer();
}

unsigned int Engine::currentFrameNumber() const {
    return _frameCounter;
}

void Engine::waitForAllWindowsInSwapGroupToOpen() {
    ZoneScoped;

    ClusterManager& cm = ClusterManager::instance();
    Node& thisNode = cm.thisNode();

    // Clear the buffers initially
    for (const std::unique_ptr<Window>& window : thisNode.windows()) {
        ZoneScopedN("Clear Windows");
        window->makeOpenGLContextCurrent();
        glDrawBuffer(GL_BACK);
        glClearColor(0.f, 0.f, 0.f, 0.f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        {
            ZoneScopedN("glfwSwapBuffers");
            glfwSwapBuffers(window->windowHandle());
        }
    }

    {
        ZoneScopedN("GLFW Poll Events");
        glfwPollEvents();
    }

    // Must wait until all nodes are running if using swap barrier
    if (cm.ignoreSync() || cm.numberOfNodes() == 1) {
        return;
    }

    // Check if swapgroups are supported
#ifdef WIN32
    const bool hasSwapGroup = glfwExtensionSupported("WGL_NV_swap_group") == GLFW_TRUE;
    Log::Info(
        hasSwapGroup ?
        "Swap groups are supported by hardware" :
        "Swap groups are not supported by hardware"
    );
#else // ^^^^ WIN32 // !WIN32 vvvv
    Log::Info("Swap groups are not supported by hardware");
#endif // WIN32

    Log::Info("Waiting for all nodes to connect");

    while (!NetworkManager::instance().areAllNodesConnected()) {
        // Swap front and back rendering buffers
        for (const std::unique_ptr<Window>& window : thisNode.windows()) {
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            glfwSwapBuffers(window->windowHandle());
        }
        {
            ZoneScopedN("GLFW Poll Events");
            glfwPollEvents();
        }

        if (_shouldTerminate || !NetworkManager::instance().isRunning() ||
            thisNode.closeAllWindows())
        {
            // We can't just exit as the client application might need the OpenGL state
            // for some cleanup.  Instead, we are calling the terminate function which
            // will cause the first `render` call to be bypassed and the cleanup should
            // work as expected
            terminate();
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void Engine::updateFrustums() const {
    ZoneScoped;

    for (const std::unique_ptr<Window>& win : windows()) {
        win->updateFrustums(_nearClipPlane, _farClipPlane);
    }
}

const Engine::Statistics& Engine::statistics() const {
    return _statistics;
}

float Engine::nearClipPlane() const {
    return _nearClipPlane;
}

float Engine::farClipPlane() const {
    return _farClipPlane;
}

void Engine::setNearAndFarClippingPlanes(float nearClippingPlane, float farClippingPlane)
{
    _nearClipPlane = nearClippingPlane;
    _farClipPlane = farClippingPlane;
    updateFrustums();
}

const Window* Engine::focusedWindow() const {
    ZoneScoped;

    const Node& thisNode = ClusterManager::instance().thisNode();
    const std::vector<std::unique_ptr<Window>>& ws = thisNode.windows();
    const auto it = std::ranges::find_if(ws, &Window::isFocused);
    return it != ws.end() ? it->get() : nullptr;
}

void Engine::setStatsGraphVisibility(bool value) {
    if (value && _statisticsRenderer == nullptr) {
        _statisticsRenderer = std::make_unique<StatisticsRenderer>(_statistics);
    }
    if (!value && _statisticsRenderer) {
        _statisticsRenderer = nullptr;
    }
}

float Engine::statsGraphScale() const {
    return _statisticsRenderer ? _statisticsRenderer->scale() : -1.f;
}

void Engine::setStatsGraphScale(float scale) {
    if (_statisticsRenderer) {
        _statisticsRenderer->setScale(scale);
    }
}

glm::vec2 Engine::statsGraphOffset() const {
    return _statisticsRenderer ? _statisticsRenderer->offset() : glm::vec2(-1.f, -1.f);
}

void Engine::setStatsGraphOffset(glm::vec2 offset) {
    if (_statisticsRenderer) {
        _statisticsRenderer->setOffset(std::move(offset));
    }
}

void Engine::takeScreenshot(std::vector<int> windowIds) {
    _shouldTakeScreenshot = true;
    _shouldTakeScreenshotIds = std::move(windowIds);
}

void Engine::resetScreenshotNumber() {
    _shotCounter = 0;
}

Engine::DrawFunction Engine::drawFunction() const {
    return _drawFn;
}

Engine::DrawFunction Engine::draw2DFunction() const {
    return _draw2DFn;
}

const Node& Engine::thisNode() const {
    return ClusterManager::instance().thisNode();
}

const std::vector<std::unique_ptr<Window>>& Engine::windows() const {
    return ClusterManager::instance().thisNode().windows();
}

User& Engine::defaultUser() {
    return ClusterManager::instance().defaultUser();
}

void Engine::setScreenshotNumber(unsigned int number) {
    _shotCounter = number;
}

unsigned int Engine::screenShotNumber() const {
    return _shotCounter;
}

void Engine::setCapturePath(std::filesystem::path path) {
    _settings.capture.capturePath = std::move(path);
    setScreenshotNumber(0);
}

void Engine::setCaptureFromBackBuffer(bool state) {
    _settings.captureBackBuffer = state;
}

StatisticsRenderer* Engine::statisticsRenderer() {
    return _statisticsRenderer.get();
}

const Engine::Settings& Engine::settings() const {
    return _settings;
}


} // namespace sgct
