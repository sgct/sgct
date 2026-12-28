/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#include <sgct/networkmanager.h>

#ifdef WIN32
#include <Windows.h>
#endif // WIN32

#include <sgct/clustermanager.h>
#include <sgct/engine.h>
#include <sgct/error.h>
#include <sgct/format.h>
#include <sgct/log.h>
#include <sgct/mutexes.h>
#include <sgct/node.h>
#include <sgct/profiling.h>
#include <sgct/shareddata.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <thread>

#ifdef WIN32
#include <ws2def.h>
#include <ws2tcpip.h>
#else // ^^^^ WIN32 // !WIN32 vvvv
// Use BSD sockets
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#endif // WIN32

#define Err(code, msg) Error(Error::Component::Network, code, msg)

namespace {
    // Creates the message for a data transfer package, the header followed by the data
    std::vector<std::byte> prepareTransferData(std::span<const std::byte> data,
                                               int32_t packageId)
    {
        using namespace sgct;

        std::vector<std::byte> buffer;
        buffer.reserve(Network::HeaderSize + data.size());
        buffer.resize(Network::HeaderSize);
        Network::writeHeader(
            buffer,
            Network::DataId,
            packageId,
            static_cast<uint32_t>(data.size())
        );
        buffer.insert(buffer.end(), data.begin(), data.end());
        return buffer;
    }

    // Creates a message that only consists of the header with the provided id
    std::array<std::byte, sgct::Network::HeaderSize> headerMessage(char id) {
        std::array<std::byte, sgct::Network::HeaderSize> data;
        sgct::Network::writeHeader(data, id, 0, 0);
        return data;
    }
} // namespace

namespace sgct {

std::condition_variable NetworkManager::cond;
std::mutex NetworkManager::condMutex;

NetworkManager* NetworkManager::_instance = nullptr;

NetworkManager& NetworkManager::instance() {
    return *_instance;
}

void NetworkManager::create(NetworkMode nm,
             std::function<void(std::span<const std::byte>, int, int)> dataTransferDecode,
                                        std::function<void(bool, int)> dataTransferStatus,
                                    std::function<void(int, int)> dataTransferAcknowledge)
{
    ZoneScoped;

    if (_instance) {
        throw std::logic_error("NetworkManager has already been created");
    }
    _instance = new NetworkManager(
        nm,
        std::move(dataTransferDecode),
        std::move(dataTransferStatus),
        std::move(dataTransferAcknowledge)
    );
}

void NetworkManager::notifyAll() {
    // Acquiring the mutex guarantees that a waiting thread is either already waiting or
    // has not checked its condition yet. Without it, the notification would be lost if it
    // happens between the check of the condition and the start of the wait
    {
        const std::unique_lock lock(condMutex);
    }
    cond.notify_all();
}

void NetworkManager::destroy() {
    delete _instance;
    _instance = nullptr;
}

NetworkManager::NetworkManager(NetworkMode nm,
             std::function<void(std::span<const std::byte>, int, int)> dataTransferDecode,
                                        std::function<void(bool, int)> dataTransferStatus,
                                    std::function<void(int, int)> dataTransferAcknowledge)
    : _dataTransferDecodeFn(std::move(dataTransferDecode))
    , _dataTransferStatusFn(std::move(dataTransferStatus))
    , _dataTransferAcknowledgeFn(std::move(dataTransferAcknowledge))
    , _mode(nm)
{
    ZoneScoped;

    Log::Debug("Initiating network API");
#ifdef WIN32
    WORD version = MAKEWORD(2, 2);

    {
        ZoneScopedN("WSAStartup");
        WSADATA wsaData;
        const int err = WSAStartup(version, &wsaData);
        if (err != 0 || LOBYTE(wsaData.wVersion) != 2 || HIBYTE(wsaData.wVersion) != 2) {
            // Incorrect WinSock version
            WSACleanup();
            throw Err(5020, "Winsock 2.2 startup failed");
        }
    }
#endif // WIN32

    Log::Debug("Getting host info");

    //
    // Get host info
    //
    // Get name & local IPs. retrieves the standard host name for the local computer
    std::array<char, 256> Buffer = {};
    {
        ZoneScopedN("gethostname");
#ifdef WIN32
        const int res = gethostname(Buffer.data(), static_cast<int>(Buffer.size()));
#else // ^^^^ WIN32 // !WIN32 vvvv
        const size_t res = gethostname(Buffer.data(), Buffer.size());
#endif // WIN32
        if (res != 0) {
#ifdef WIN32
            WSACleanup();
#endif // WIN32
            throw Err(5027, "Failed to get local host name");
        }
    }

    std::string hostName = Buffer.data();
    // Add hostname and adress in lower case
    std::ranges::transform(
        hostName,
        hostName.begin(),
        [](char c) { return static_cast<char>(::tolower(c)); }
    );
    _localAddresses.push_back(hostName);

    addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    // hints.ai_family = AF_UNSPEC; // either IPV4 or IPV6
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;

    addrinfo* info = nullptr;
    {
        ZoneScopedN("getaddrinfo");
        const int result = getaddrinfo(Buffer.data(), "http", &hints, &info);
        if (result != 0) {
            std::string err = std::to_string(Network::lastError());
            throw Err(5028, std::format("Failed to get address info: {}", err));
        }
    }
    std::vector<std::string> dnsNames;
    std::array<char, INET_ADDRSTRLEN> addr = {};
    for (addrinfo* p = info; p != nullptr; p = p->ai_next) {
        ZoneScopedN("inet_ntop");
        sockaddr_in* sockaddr_ipv4 = reinterpret_cast<sockaddr_in*>(p->ai_addr);
        inet_ntop(AF_INET, &sockaddr_ipv4->sin_addr, addr.data(), INET_ADDRSTRLEN);
        if (p->ai_canonname) {
            dnsNames.emplace_back(p->ai_canonname);
        }
        // Using .data() instead of .begin() + .end() as we want to stop at the first \0
        _localAddresses.emplace_back(addr.data());
    }

    freeaddrinfo(info);

    for (std::string& dns : dnsNames) {
        std::ranges::transform(
            dns,
            dns.begin(),
            [](char c) { return static_cast<char>(::tolower(c)); }
        );
        _localAddresses.push_back(std::move(dns));
    }

    // Add the loop-back
    _localAddresses.emplace_back("127.0.0.1");
    _localAddresses.emplace_back("localhost");

    Log::Debug("Detected local addresses:");
    for (const std::string& address : _localAddresses) {
        Log::Debug(std::format("  {}", address));
    }
}

NetworkManager::~NetworkManager() {
    ZoneScoped;

    {
        const std::unique_lock lock(mutex::DataSync);
        _isRunning = false;
    }
    notifyAll();

    // Signal to terminate
    for (const std::unique_ptr<Network>& connection : _networkConnections) {
        connection->initShutdown();
    }

    // Destroying the connections waits for their threads, which run the remaining
    // callbacks, so no additional waiting is necessary
    _networkConnections.clear();
    _syncConnections.clear();
    _dataTransferConnections.clear();

#ifdef WIN32
    WSACleanup();
#endif // WIN32
    Log::Info("Network API closed");
}

void NetworkManager::initialize() {
    ZoneScoped;

    ClusterManager& cm = ClusterManager::instance();

    _isServer = [&](NetworkMode nm) {
        switch (nm) {
            case NetworkMode::Remote: return matchesAddress(cm.serverAddress());
            case NetworkMode::LocalServer: return true;
            case NetworkMode::LocalClient: return false;
            default: throw std::logic_error("Unhandled case label");
        }
    }(_mode);

    if (_isServer) {
        Log::Info("This computer is the network server");
    }
    else {
        Log::Info("This computer is the network client");
    }

    if (cm.thisNode().address().empty()) {
        throw Err(5021, "No address information for this node available");
    }

    std::string remoteAddress;
    if (_mode == NetworkMode::Remote) {
        if (cm.serverAddress().empty()) {
            throw Err(5022, "No address information for server available");
        }
        remoteAddress = cm.serverAddress();
    }
    else {
        // Local (not remote)
        remoteAddress = "127.0.0.1";
    }

    // If faking an address (running local) then add it to the search list
    if (_mode != NetworkMode::Remote) {
        _localAddresses.push_back(cm.thisNode().address());
    }

    // Add Cluster Functionality
    if (ClusterManager::instance().numberOfNodes() > 1) {
        ZoneScopedN("Create cluster connections");
        // Sanity check if port is used somewhere else
        for (size_t i = 0; i < _networkConnections.size(); i++) {
            const int port = _networkConnections[i]->port();
            if (port == cm.thisNode().syncPort() ||
                port == cm.thisNode().dataTransferPort())
            {
                throw Err(
                    5023,
                    std::format(
                        "Port {} is already used by connection {}",
                        cm.thisNode().syncPort(), i
                    )
                );
            }
        }

        // If client
        if (!_isServer) {
            addConnection(cm.thisNode().syncPort(), remoteAddress);
            _networkConnections.back()->setDecodeFunction(
                std::bind_front(&SharedData::storeReceivedData, &SharedData::instance())
            );

            // Add data transfer connection
            if (cm.thisNode().dataTransferPort() > 0 && !remoteAddress.empty()) {
                addConnection(
                    cm.thisNode().dataTransferPort(),
                    remoteAddress,
                    Network::ConnectionType::DataTransfer
                );
                if (_dataTransferDecodeFn) {
                    _networkConnections.back()->setPackageDecodeFunction(
                        _dataTransferDecodeFn
                    );
                }

                // Acknowledge callback
                if (_dataTransferAcknowledgeFn) {
                    _networkConnections.back()->setAcknowledgeFunction(
                        _dataTransferAcknowledgeFn
                    );
                }
            }
        }

        // Add all connections from config file
        for (int i = 0; i < cm.numberOfNodes(); i++) {
            const Node& n = cm.node(i);

            // Don't add itself if server
            if (_isServer && !matchesAddress(n.address())) {
                addConnection(n.syncPort(), remoteAddress);

                _networkConnections.back()->setDecodeFunction(
                    [](std::span<const std::byte> data) {
                        std::string_view msg = std::string_view(
                            reinterpret_cast<const char*>(data.data()),
                            data.size()
                        );
                        // The message ends at the first null character
                        msg = msg.substr(0, msg.find('\0'));
                        Log::Info(std::format("[client]: {} [end]", msg));
                    }
                );

                // Add data transfer connection
                if (n.dataTransferPort() != 0 && !remoteAddress.empty()) {
                    addConnection(
                        n.dataTransferPort(),
                        remoteAddress,
                        Network::ConnectionType::DataTransfer
                    );
                    if (_dataTransferDecodeFn) {
                        _networkConnections.back()->setPackageDecodeFunction(
                            _dataTransferDecodeFn
                        );
                    }

                    // Acknowledge callback
                    if (_dataTransferAcknowledgeFn) {
                        _networkConnections.back()->setAcknowledgeFunction(
                            _dataTransferAcknowledgeFn
                        );
                    }
                }
            }
        }
    }

    // Start the threads only now that the list of connections is no longer modified and
    // all callbacks are set. A connection that is established immediately would otherwise
    // update the connection status before it is part of the list, which stops a client
    for (const std::unique_ptr<Network>& connection : _networkConnections) {
        connection->initialize();
    }

    Log::Debug(
        std::format("Cluster sync: {}", cm.firmFrameLockSyncStatus() ? "firm" : "loose")
    );
}

void NetworkManager::clearCallbacks() {
    _dataTransferDecodeFn = nullptr;
    _dataTransferStatusFn = nullptr;
    _dataTransferAcknowledgeFn = nullptr;
}

std::optional<std::pair<double, double>> NetworkManager::sync(SyncMode sm) const {
    if (_syncConnections.empty()) {
        return std::nullopt;
    }
    // A peer can disappear at any time, also in the middle of a send. The receiving thread
    // of the connection handles the disconnect. Here, it must not stop this frame from
    // being sent to the other nodes, or end the render loop
    auto send = [](const Network& connection, auto&& fn) {
        try {
            fn();
        }
        catch (const Error& e) {
            Log::Warning(std::format("Connection {}: {}", connection.id(), e.what()));
        }
    };
    if (sm == SyncMode::SendDataToClients) {
        double maxTime = -std::numeric_limits<double>::max();
        double minTime = std::numeric_limits<double>::max();

        bool hasFoundConnection = false;
        for (Network* connection : _syncConnections) {
            if (!connection->isServer() || !connection->isConnected()) {
                continue;
            }

            hasFoundConnection = true;

            const double currentTime = connection->loopTime();
            maxTime = std::max(currentTime, maxTime);
            minTime = std::min(currentTime, minTime);

            const int currentSize =
                SharedData::instance().dataSize() - static_cast<int>(Network::HeaderSize);

            // Iterate counter
            const int currentFrame = connection->iterateFrameCounter();

            const std::span<std::byte> dataBlock = SharedData::instance().dataBlock();
            Network::writeHeader(
                dataBlock,
                Network::DataId,
                currentFrame,
                static_cast<uint32_t>(currentSize)
            );
            send(*connection, [&]() { connection->sendData(dataBlock); });
        }

        if (hasFoundConnection) {
            return std::pair(minTime, maxTime);
        }
    }
    else if (sm == SyncMode::Acknowledge) {
        for (Network* connection : _syncConnections) {
            if (!connection->isServer() && connection->isConnected()) {
                // The servers's render function is locked until a message starting with
                // the ack-byte is received.
                send(*connection, [&]() { connection->pushClientMessage(); });
            }
        }
    }
    return std::nullopt;
}

bool NetworkManager::isSyncComplete() const {
    const std::unique_lock lock(mutex::DataSync);
    const unsigned int counter = static_cast<unsigned int>(
        std::ranges::count_if(_syncConnections, &Network::isUpdated)
    );
    return (counter == _nActiveSyncConnections);
}

void NetworkManager::transferData(std::span<const std::byte> data, int packageId) const {
    const std::vector<std::byte> buffer = prepareTransferData(data, packageId);
    for (Network* connection : _dataTransferConnections) {
        if (!connection->isConnected()) {
            continue;
        }
        try {
            connection->sendData(buffer);
        }
        catch (const Error& e) {
            // That node is gone. Its own thread handles the disconnect
            Log::Warning(std::format("Connection {}: {}", connection->id(), e.what()));
        }
    }
}

void NetworkManager::transferData(std::span<const std::byte> data, int packageId,
                                  const Network& connection) const
{
    if (!connection.isConnected()) {
        return;
    }
    try {
        connection.sendData(prepareTransferData(data, packageId));
    }
    catch (const Error& e) {
        // That node is gone. Its own thread handles the disconnect
        Log::Warning(std::format("Connection {}: {}", connection.id(), e.what()));
    }
}

unsigned int NetworkManager::activeConnectionsCount() const {
    const std::unique_lock lock(mutex::DataSync);
    return _nActiveConnections;
}

int NetworkManager::connectionsCount() const {
    const std::unique_lock lock(mutex::DataSync);
    return static_cast<int>(_networkConnections.size());
}

int NetworkManager::syncConnectionsCount() const {
    const std::unique_lock lock(mutex::DataSync);
    return static_cast<int>(_syncConnections.size());
}

const Network& NetworkManager::connection(int index) const {
    return *_networkConnections[index];
}

const Network& NetworkManager::syncConnection(int index) const {
    return *_syncConnections[index];
}

void NetworkManager::updateConnectionStatus(Network& connection) {
    Log::Debug(std::format("Updating status for connection {}", connection.id()));

    // Both connection threads report independently. Count and publish under the
    // same lock so an older snapshot cannot overwrite a more recent one.
    std::unique_lock lock(mutex::DataSync);
    if (!_isRunning) {
        return;
    }

    unsigned int nConnections = 0;
    unsigned int nConnectedSync = 0;
    unsigned int nConnectedDataTransfer = 0;

    const size_t totalNConnections = _networkConnections.size();
    const size_t totalNSyncConnections = _syncConnections.size();
    const size_t totalNTransferConnections = _dataTransferConnections.size();

    // Count connections
    for (const std::unique_ptr<Network>& conn : _networkConnections) {
        if (conn->isConnected()) {
            nConnections++;
            if (conn->type() == Network::ConnectionType::SyncConnection) {
                nConnectedSync++;
            }
            else if (conn->type() == Network::ConnectionType::DataTransfer) {
                nConnectedDataTransfer++;
            }
        }
    }

    // The data transfer connection can come up before the sync connection.
    // Only the loss of an established sync connection stops a client.
    if (!_isServer && _nActiveSyncConnections > 0 && nConnectedSync == 0) {
        _isRunning = false;
    }
    _nActiveConnections = nConnections;
    _nActiveSyncConnections = nConnectedSync;
    _nActiveDataTransferConnections = nConnectedDataTransfer;

    const bool allNodesConnected =
        (nConnectedSync == totalNSyncConnections) &&
        (nConnectedDataTransfer == totalNTransferConnections);
    if (_isServer) {
        _allNodesConnected = allNodesConnected;
        _clusterHasStarted = _clusterHasStarted || allNodesConnected;
    }
    const bool clusterHasStarted = _clusterHasStarted;
    lock.unlock();

    Log::Info(std::format(
        "Number of active connections {} of {}", nConnections, totalNConnections
    ));
    Log::Debug(std::format(
        "Number of connected sync nodes {} of {}", nConnectedSync, totalNSyncConnections
    ));
    Log::Debug(std::format(
        "Number of connected data transfer nodes {} of {}",
        nConnectedDataTransfer, totalNTransferConnections
    ));

    if (_isServer) {
        // Send cluster connected message to clients. Once the cluster has started, a client
        // that reconnects gets it as well while other nodes are missing. Otherwise a single
        // broken node would keep all other restarted nodes waiting
        if (clusterHasStarted && connection.isConnected()) {
            for (const std::unique_ptr<Network>& conn : _networkConnections) {
                if (!conn->isConnected()) {
                    continue;
                }
                try {
                    conn->sendData(headerMessage(Network::ConnectedId));
                }
                catch (const Error& e) {
                    // That node is gone. Its own thread handles the disconnect
                    Log::Warning(std::format("Connection {}: {}", conn->id(), e.what()));
                }
            }
        }

        // Wake up the connection handler thread on server
        connection.startConnectionConditionVar().notify_all();
    }

    if (connection.type() == Network::ConnectionType::DataTransfer) {
        if (_dataTransferStatusFn) {
            _dataTransferStatusFn(connection.isConnected(), connection.id());
        }
    }

    // Signal done to caller
    notifyAll();
}

void NetworkManager::setAllNodesConnected() {
    const std::unique_lock lock(mutex::DataSync);

    if (!_isServer) {
        const unsigned int nConn =
            static_cast<unsigned int>(_dataTransferConnections.size());
        _allNodesConnected = (_nActiveSyncConnections == 1) &&
                             (_nActiveDataTransferConnections == nConn);
    }
}

void NetworkManager::addConnection(int port, std::string address,
                                   Network::ConnectionType connectionType)
{
    ZoneScoped;

    if (port == 0) {
        throw Err(5025, std::format("No port provided for connection to {}", address));
    }

    if (address.empty()) {
        throw Err(5026, std::format("Empty address for connection to {}", port));
    }

    auto net = std::make_unique<Network>(
        port,
        std::move(address),
        _isServer,
        connectionType
    );
    Log::Debug(std::format(
        "Initiating connection {} at port {}", _networkConnections.size(), port
    ));
    net->setUpdateFunction([this](Network& c) { updateConnectionStatus(c); });
    net->setConnectedFunction([this]() { setAllNodesConnected(); });

    // The threads of the connection are started at the end of `initialize`, when all
    // connections exist and have their callbacks. Starting them here would let them use
    // the list of connections while it is still being modified
    _networkConnections.push_back(std::move(net));

    // Update the previously existing shortcuts (maybe remove them altogether?)
    _syncConnections.clear();
    _dataTransferConnections.clear();

    for (const std::unique_ptr<Network>& connection : _networkConnections) {
        switch (connection->type()) {
            case Network::ConnectionType::SyncConnection:
                _syncConnections.push_back(connection.get());
                break;
            case Network::ConnectionType::DataTransfer:
                _dataTransferConnections.push_back(connection.get());
                break;
        }
    }
}

bool NetworkManager::matchesAddress(std::string_view address) const {
    ZoneScoped;

    return std::ranges::contains(_localAddresses, address);
}

bool NetworkManager::isComputerServer() const {
    return _isServer;
}

bool NetworkManager::isRunning() const {
    const std::unique_lock lock(mutex::DataSync);
    return _isRunning;
}

bool NetworkManager::areAllNodesConnected() const {
    const std::unique_lock lock(mutex::DataSync);
    return _allNodesConnected;
}

} // namespace sgct
