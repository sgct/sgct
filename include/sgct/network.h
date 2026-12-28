/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#ifndef __SGCT__NETWORK__H__
#define __SGCT__NETWORK__H__

#include <sgct/sgctexports.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#ifdef WIN32
using SGCT_SOCKET = size_t;
#else // ^^^^ WIN32 // !WIN32 vvvv
using SGCT_SOCKET = int;
#endif // WIN32

namespace sgct {

/**
 * Network manages peer-to-peer tcp connections.
 */
class SGCT_EXPORT Network {
public:
    // ASCII device control chars = 17, 18, 19 & 20
    static constexpr char DefaultId = 0;
    static constexpr char Ack = 6;
    static constexpr char DataId = 17;
    static constexpr char ConnectedId = 18;
    static constexpr char DisconnectId = 19;

    enum class ConnectionType { SyncConnection, DataTransfer };

    static constexpr size_t HeaderSize = 13;

    /**
     * Writes the header of a message into the first #HeaderSize bytes of the \p buffer:
     * the \p id, the frame number of a sync message or the package id of a data transfer
     * message, and the size of the data that follows the header. The uncompressed size
     * is set to #DefaultId, as compression is not used.
     */
    static void writeHeader(std::span<std::byte> buffer, char id, int32_t frame,
        uint32_t dataSize);

    /**
     * \return The last error code
     */
    static int lastError();

    /**
     * \param port The network port (TCP)
     * \param address The hostname, IPv4 address or IPv6 address
     * \param isServer Indicates if this connection is a server or client
     * \param t The type of connection
     */
    Network(int port, const std::string& address, bool isServer, ConnectionType t);
    ~Network();

    void initialize();

    /**
     * Waits for the threads of this connection to finish and removes the callbacks. The
     * threads only finish after #initShutdown was called to interrupt socket I/O.
     */
    void closeNetwork();
    void initShutdown();

    /**
     * Sets the function that is called with the data of each received sync message.
     */
    void setDecodeFunction(std::function<void(std::span<const std::byte>)> fn);

    /**
     * Sets the function that is called with each received data transfer package. The
     * parameters are the data of the package, the package id, and the id of this
     * connection.
     */
    void setPackageDecodeFunction(
        std::function<void(std::span<const std::byte>, int, int)> fn);
    void setUpdateFunction(std::function<void(Network&)> fn);
    void setConnectedFunction(std::function<void()> fn);
    void setAcknowledgeFunction(std::function<void(int, int)> fn);

    void setConnectedStatus(bool state);
    /**
     * Closes the socket and resets it to an invalid socket, so that it is not closed a
     * second time.
     */
    void closeSocket(std::atomic<SGCT_SOCKET>& lSocket);

    ConnectionType type() const;
    int id() const;
    bool isServer() const;
    bool isConnected() const;

    int sendFrameCurrent() const;
    int recvFrameCurrent() const;
    int recvFramePrevious() const;

    /**
     * Get the time in seconds from send to receive of sync data.
     */
    double loopTime() const;

    /**
     * This function compares the received frame number with the sent frame number. The
     * server starts by sending a frame sync number to the client. The client receives the
     * sync frame number and sends it back after drawing when ready for buffer swap. When
     * the server gets a frame sync number equal to the sent number it swaps buffers.
     *
     * \return `true` if updates has been received
     */
    bool isUpdated() const;

    /**
     * Sends the \p data over the connection. The function returns once all of the data
     * was handed to the operating system. A server disconnects a client that does not
     * accept any data for several seconds, for example because its computer halted, as it
     * would hold up all other clients.
     *
     * \throw Error If the data could not be sent
     */
    void sendData(std::span<const std::byte> data) const;

    /**
     * Ends the connection to the other side. The communication thread closes the socket
     * and updates the connection status. A server then waits for the client to connect
     * again.
     */
    void disconnect() const;

    /**
     * Iterates the send frame number and returns the new frame number.
     */
    int iterateFrameCounter();

    /**
     * The client sends ack message to server + console messages.
     */
    void pushClientMessage();

    /**
     * \return The port of this connection
     */
    int port() const;

    std::condition_variable& startConnectionConditionVar();

private:
    Network(const Network&) = delete;
    Network(Network&&) = delete;
    Network& operator=(const Network&) = delete;
    Network& operator=(Network&&) = delete;

    void setRecvFrame(int i);
    void updateBuffer(std::vector<char>& buffer, uint32_t reqSize, uint32_t& currSize);
    int readSyncMessage(std::array<char, HeaderSize>& header, int32_t& syncFrame,
        uint32_t& dataSize, uint32_t& uncompressedDataSize);
    int readDataTransferMessage(std::array<char, HeaderSize>& header, int32_t& packageId,
        uint32_t& dataSize, uint32_t& uncompressedDataSize);
    int readExternalMessage();

    void communicationHandler();
    void connectionHandler();

    // The main thread interrupts I/O. The reader keeps its socket until it exits.
    std::atomic<SGCT_SOCKET> _socket;
    std::atomic<SGCT_SOCKET> _listenSocket;

    const ConnectionType _connectionType = ConnectionType::SyncConnection;
    std::atomic_bool _isServer;
    std::atomic_bool _isConnected = false;
    std::atomic_bool _isUpdated = false;
    std::atomic<int32_t> _currentSendFrame = 0;
    std::atomic<int32_t> _previousSendFrame = 0;
    std::atomic<int32_t> _currentRecvFrame = 0;
    std::atomic<int32_t> _previousRecvFrame = -1;
    std::atomic_bool _shouldTerminate = false; // set to true upon exit

    mutable std::mutex _connectionMutex;
    // Prevents messages that are sent from different threads from being interleaved
    mutable std::mutex _sendMutex;
    // Receives the messages of the connection. It is (re)started by the _mainThread
    std::jthread _commThread;
    // Runs the connection handler, which starts the _commThread
    std::jthread _mainThread;

    double _timeStampSend = 0.0;
    std::atomic<double> _timeStampTotal = 0.0;
    int _id;
    uint32_t _bufferSize = 1024;
    uint32_t _uncompressedBufferSize = _bufferSize;
    std::atomic<uint32_t> _requestedSize = _bufferSize;
    const int _port = -1;

    std::vector<char> _recvBuffer;
    std::vector<char> _uncompressBuffer;
    char _headerId = 0;

    std::condition_variable _startConnectionCond;

    std::function<void(std::span<const std::byte>)> _decoderCallback;
    std::function<void(std::span<const std::byte>, int, int)> _packageDecoderCallback;
    std::function<void(Network&)> _updateCallback;
    std::function<void()> _connectedCallback;
    std::function<void(int, int)> _acknowledgeCallback;
};

} // namespace sgct

#endif // __SGCT__NETWORK__H__
