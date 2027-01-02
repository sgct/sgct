/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2027                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__NETWORKMANAGER__H__
#define __SGCT__NETWORKMANAGER__H__

#include <sgct/sgctexports.h>

#include <sgct/network.h>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sgct {

class Network;

/**
 * The network manager manages all network connections for SGCT.
 */
class SGCT_EXPORT NetworkManager {
public:
    enum class SyncMode { SendDataToClients = 0, Acknowledge };
    enum class NetworkMode { Remote = 0, LocalServer, LocalClient };

    static NetworkManager& instance();

    /**
     * Creates the network manager.
     *
     * \param nm Determines whether this node is a server or a client
     * \param dataTransferDecode Called with each received data transfer package. The
     *        parameters are the data of the package, the package id, and the id of the
     *        connection on which it was received
     * \param dataTransferStatus Called when the connection status of a data transfer
     *        connection changes. The parameters are whether the connection is now
     *        connected, and the id of the connection
     * \param dataTransferAcknowledge Called when the receiver acknowledged a package. The
     *        parameters are the package id and the id of the connection
     */
    static void create(NetworkMode nm,
        std::function<void(std::span<const std::byte>, int, int)> dataTransferDecode,
        std::function<void(bool, int)> dataTransferStatus,
        std::function<void(int, int)> dataTransferAcknowledge);
    static void destroy();

    static std::condition_variable cond;

    /// The mutex that has to be held while checking a condition and waiting on #cond
    static std::mutex condMutex;

    /**
     * Wakes up all threads that are waiting on #cond. This function has to be used
     * instead of notifying #cond directly, as it prevents a notification from being lost
     * if it happens between a thread checking its condition and starting to wait.
     */
    static void notifyAll();

    ~NetworkManager();

    void initialize();
    void clearCallbacks();

    /**
     * \param sm If this application is server in cluster then set to true
     * \return The min-max pair of the looping time to all connections if data was sent to
     *         the clients. If it was the acknowledge data call or no connections are
     *         available, a `nullopt` is returned
     */
    std::optional<std::pair<double, double>> sync(SyncMode sm) const;

    /**
     * Compare if the last frame and current frames are different -> data update and if
     * send frame == recieved frame
     */
    bool isSyncComplete() const;

    bool matchesAddress(std::string_view address) const;

    /**
     * Retrieve the node id if this node is part of the cluster configuration.
     */
    bool isComputerServer() const;
    bool isRunning() const;
    bool areAllNodesConnected() const;
    /**
     * Sends the \p data with the \p packageId to all connected data transfer connections.
     */
    void transferData(std::span<const std::byte> data, int packageId) const;

    /**
     * Sends the \p data with the \p packageId to the \p connection if it is connected.
     */
    void transferData(std::span<const std::byte> data, int packageId,
        const Network& connection) const;

    unsigned int activeConnectionsCount() const;
    int connectionsCount() const;
    int syncConnectionsCount() const;
    const Network& connection(int index) const;
    const Network& syncConnection(int index) const;

private:
    static NetworkManager* _instance;

    NetworkManager(NetworkMode nm,
        std::function<void(std::span<const std::byte>, int, int)> dataTransferDecode,
        std::function<void(bool, int)> dataTransferStatus,
        std::function<void(int, int)> dataTransferAcknowledge);
    NetworkManager(const NetworkManager&) = delete;
    NetworkManager(NetworkManager&&) = delete;
    NetworkManager& operator=(const NetworkManager&) = delete;
    NetworkManager& operator=(NetworkManager&&) = delete;


    void addConnection(int port, std::string address,
        Network::ConnectionType connectionType = Network::ConnectionType::SyncConnection);
    void updateConnectionStatus(Network& connection);
    void setAllNodesConnected();

    // The decode and acknowledge functions are copied into every data transfer
    // connection, so that each connection keeps its own copy until its threads are
    // finished, even if #clearCallbacks is called before
    std::function<void(std::span<const std::byte>, int, int)> _dataTransferDecodeFn;
    std::function<void(bool, int)> _dataTransferStatusFn;
    std::function<void(int, int)> _dataTransferAcknowledgeFn;

    // This could be a std::vector<Network>, but Network is not move-constructible
    // because of the std::condition_variable in it
    std::vector<std::unique_ptr<Network>> _networkConnections;
    std::vector<Network*> _syncConnections;
    std::vector<Network*> _dataTransferConnections;

    std::vector<std::string> _localAddresses;

    bool _isServer = true;
    bool _isRunning = true;
    bool _allNodesConnected = false;
    // Server only: all nodes have been connected at some point
    bool _clusterHasStarted = false;
    const NetworkMode _mode;
    unsigned int _nActiveConnections = 0;
    unsigned int _nActiveSyncConnections = 0;
    unsigned int _nActiveDataTransferConnections = 0;
};

} // namespace sgct

#endif // __SGCT__NETWORKMANAGER__H__
