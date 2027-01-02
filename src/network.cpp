/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2027                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md            *
 ****************************************************************************************/

#include <sgct/network.h>

#ifdef WIN32
#include <Windows.h>
#include <winsock2.h>
#include <ws2def.h>
#include <ws2tcpip.h>
#define SGCT_ERRNO WSAGetLastError()
#else // ^^^^ WIN32 // !WIN32 vvvv
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <cerrno>
#include <netdb.h>
#include <poll.h>
#include <unistd.h>
#define SOCKET_ERROR (-1)
#define INVALID_SOCKET (~0)
#define NO_ERROR 0L
#define SGCT_ERRNO errno
#endif // WIN32

#include <sgct/clustermanager.h>
#include <sgct/engine.h>
#include <sgct/error.h>
#include <sgct/format.h>
#include <sgct/log.h>
#include <sgct/networkmanager.h>
#include <sgct/profiling.h>
#include <sgct/shareddata.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstring>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

#define Err(code, msg) sgct::Error(sgct::Error::Component::Network, code, msg)

namespace {
    constexpr int MaxNumberOfAttempts = 10;

    constexpr int MaxNetworkSyncFrameNumber = 10000;

    // Sending to a connection that was closed by the other side raises SIGPIPE on POSIX
    // systems, which terminates the application unless the signal is suppressed. The send
    // then fails with an error instead, which is handled like any other failed send
#ifdef MSG_NOSIGNAL
    constexpr int SendFlags = MSG_NOSIGNAL;
#else // ^^^^ MSG_NOSIGNAL // !MSG_NOSIGNAL vvvv
    constexpr int SendFlags = 0;
#endif // MSG_NOSIGNAL

    // shutdown(SD_BOTH) need not wake a pending Winsock recv. Never leave a
    // blocking operation outstanding when the peer stops sending or reading.
    // A timeout only lets the caller check for shutdown, it is not an I/O error.
    constexpr int ShutdownCheckMs = 100;

    // How long a server waits for a client that does not accept any data
    constexpr std::chrono::seconds SendTimeout = std::chrono::seconds(5);

#ifdef WIN32
    bool waitForSocket(SOCKET socket, short events) {
        WSAPOLLFD fd = { socket, events, 0 };
        return WSAPoll(&fd, 1, ShutdownCheckMs) != SOCKET_ERROR;
    }
#else // ^^^^ WIN32 // !WIN32 vvvv
    bool waitForSocket(int socket, short events) {
        pollfd fd = { socket, events, 0 };
        return poll(&fd, 1, ShutdownCheckMs) != SOCKET_ERROR || errno == EINTR;
    }
#endif // WIN32

    int receiveSome(SGCT_SOCKET socket, char* buffer, int length,
                    const std::atomic_bool& stop)
    {
        int attempts = 0;
        while (!stop) {
            const int n = static_cast<int>(recv(socket, buffer, length, 0));
            if (n != SOCKET_ERROR) {
                return n;
            }
#ifdef WIN32
            const int error = SGCT_ERRNO;
            if (error == WSAEWOULDBLOCK) {
                if (!waitForSocket(socket, POLLRDNORM)) {
                    return SOCKET_ERROR;
                }
                continue;
            }
            const bool interrupted = error == WSAEINTR;
#else // ^^^^ WIN32 // !WIN32 vvvv
            const bool interrupted = errno == EINTR;
#endif // WIN32
            if (!interrupted || ++attempts > MaxNumberOfAttempts) {
                return SOCKET_ERROR;
            }
        }
        return 0;
    }

    int receiveData(SGCT_SOCKET socket, char* buffer, int length,
                    const std::atomic_bool& stop)
    {
        int received = 0;
        while (received < length) {
            const int n = receiveSome(socket, buffer + received, length - received, stop);
            if (n <= 0) {
                return n;
            }
            received += n;
        }
        return received;
    }

    void setOptions(SGCT_SOCKET socket, sgct::Network::ConnectionType connectionType) {
        constexpr int TrueFlag = 1;

        // Insert no delay, disable nagle's algorithm
        const int delayRes = setsockopt(
            socket,        // socket affected
            IPPROTO_TCP,   // set option at TCP level
            TCP_NODELAY,   // name of option
            reinterpret_cast<const char*>(&TrueFlag), // the cast is historical cruft
            sizeof(int)    // length of option value
        );

        if (delayRes != NO_ERROR) {
            throw Err(
                5005,
                std::format("Failed to set network no-delay option: {}", SGCT_ERRNO)
            );
        }

        // Set timeout
        constexpr int Timeout = 0; // infinite
        setsockopt(
            socket,
            SOL_SOCKET,
            SO_SNDTIMEO,
            reinterpret_cast<const char*>(&Timeout),
            sizeof(Timeout)
        );

        const int sockoptRes = setsockopt(
            socket,
            SOL_SOCKET,
            SO_REUSEADDR,
            reinterpret_cast<const char*>(&TrueFlag),
            sizeof(TrueFlag)
        );
        if (sockoptRes == SOCKET_ERROR) {
            throw Err(5006, std::format("Failed to set reuse address: {}", SGCT_ERRNO));
        }

        if (connectionType != sgct::Network::ConnectionType::SyncConnection) {
            // Set on all connections types, cluster nodes sends data several times per
            // second so there is no need so send alive packages
            const int iResult = setsockopt(
                socket,
                SOL_SOCKET,
                SO_KEEPALIVE,
                reinterpret_cast<const char*>(&TrueFlag),
                sizeof(TrueFlag)
            );
            if (iResult == SOCKET_ERROR) {
                throw Err(5009, std::format("Failed to set keep alive: {}", SGCT_ERRNO));
            }
        }
    }

    std::string typeStr(sgct::Network::ConnectionType ct) {
        switch (ct) {
            case sgct::Network::ConnectionType::SyncConnection: return "sync";
            case sgct::Network::ConnectionType::DataTransfer:   return "data transfer";
            default:                       throw std::logic_error("Unhandled case label");
        }
    }

    bool isDisconnectPackage(const char* header) {
        constexpr std::array<const char, 8> rhs = {
            sgct::Network::DisconnectId, 24, '\r', '\n', 27, '\r', '\n', '\0'
        };
        return std::string_view(header, 8) == std::string_view(rhs.data(), 8);
    }

    // The values in the messages are copied in the byte order of the machine, and the
    // receiving node interprets them in its own byte order
    static_assert(
        std::endian::native == std::endian::little,
        "The network messages are only defined for little-endian machines"
    );

    // Every message starts with a header of `Network::HeaderSize` bytes. The first byte
    // is the type of the message, followed by three 4-byte values at these offsets

    /// The frame number of a sync message, or the package id of a data transfer message
    constexpr size_t FrameOffset = 1;
    /// The number of bytes of data that follow the header
    constexpr size_t SizeOffset = 5;
    /// The uncompressed size of the data. Compression is not used, so it is always 0
    constexpr size_t UncompressedSizeOffset = 9;

    template <typename R>
    concept ByteBuffer =
        std::ranges::contiguous_range<R> && std::ranges::sized_range<R> &&
        sizeof(std::ranges::range_value_t<R>) == 1;

    // Copies the bytes of the value into the buffer starting at the offset. The position
    // does not have to be aligned for `T`
    template <typename T, ByteBuffer R>
        requires std::is_trivially_copyable_v<T>
    void writeAt(R&& buffer, size_t offset, const T& value) {
        assert(offset + sizeof(T) <= std::ranges::size(buffer));
        std::memcpy(std::ranges::data(buffer) + offset, &value, sizeof(T));
    }

    // Returns the value of type `T` whose bytes start at the offset in the buffer. The
    // position does not have to be aligned for `T`
    template <typename T, ByteBuffer R>
        requires std::is_trivially_copyable_v<T>
    T readAt(const R& buffer, size_t offset) {
        assert(offset + sizeof(T) <= std::ranges::size(buffer));
        std::array<std::byte, sizeof(T)> bytes;
        std::memcpy(bytes.data(), std::ranges::data(buffer) + offset, sizeof(T));
        return std::bit_cast<T>(bytes);
    }
} // namespace

namespace sgct {

void Network::writeHeader(std::span<std::byte> buffer, char id, int32_t frame,
                          uint32_t dataSize)
{
    std::ranges::fill(buffer.first(HeaderSize), std::byte(DefaultId));
    buffer[0] = std::byte(id);
    writeAt(buffer, FrameOffset, frame);
    writeAt(buffer, SizeOffset, dataSize);
}

int Network::lastError() {
    return SGCT_ERRNO;
}

Network::Network(int port, const std::string& address, bool isServer, ConnectionType t)
    : _socket(INVALID_SOCKET)
    , _listenSocket(INVALID_SOCKET)
    , _connectionType(t)
    , _isServer(isServer)
    , _port(port)
{
    static int id = 0;
    _id = id;
    id++;

    if (_connectionType == ConnectionType::SyncConnection) {
        _bufferSize = static_cast<uint32_t>(SharedData::instance().bufferSize());
        _uncompressedBufferSize = _bufferSize;
    }

    addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;

    // Resolve the local address and port to be used by the server
    const char* a = _isServer ? nullptr : address.c_str();
    std::string portStr = std::to_string(_port);
    addrinfo* res = nullptr;
    const int addrRes = getaddrinfo(a, portStr.c_str(), &hints, &res);
    if (addrRes != 0) {
        throw Err(5000, "Failed to parse hints for connection");
    }
    // Frees the address information on all paths out of the constructor
    struct AddrInfoDeleter {
        void operator()(addrinfo* info) const {
            freeaddrinfo(info);
        }
    };
    const std::unique_ptr<addrinfo, AddrInfoDeleter> resGuard(res);

    if (_isServer) {
        // Create a SOCKET for the server to listen for client connections
        _listenSocket = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (_listenSocket == INVALID_SOCKET) {
            throw Err(5001, "Failed to listen init socket");
        }

        try {
            setOptions(_listenSocket, type());
        }
        catch (...) {
            closeSocket(_listenSocket);
            _listenSocket = INVALID_SOCKET;
            throw;
        }

        // Setup the TCP listening socket
        const int addrlen = static_cast<int>(res->ai_addrlen);
        // The global namespace prevents std::bind from being found for the atomic socket
        const int bindResult = ::bind(_listenSocket, res->ai_addr, addrlen);
        if (bindResult == SOCKET_ERROR) {
#ifdef WIN32
            closesocket(_listenSocket);
#else // ^^^^ WIN32 // !WIN32 vvvv
            close(_listenSocket);
#endif // WIN32
            throw Err(5002, "Bind socket call failed");
        }

        if (listen(_listenSocket, SOMAXCONN) == SOCKET_ERROR) {
#ifdef WIN32
            closesocket(_listenSocket);
#else // ^^^^ WIN32 // !WIN32 vvvv
            close(_listenSocket);
#endif // WIN32
            throw Err(5003, "Listen call failed");
        }
    }
    else {
        // Client socket: Connect to server
        while (!_shouldTerminate) {
            Log::Info(std::format(
                "Attempting to connect to server (id: {}, ip: {}, type: {})",
                _id, address, typeStr(type())
            ));

            _socket = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
            if (_socket == INVALID_SOCKET) {
                    throw Err(5004, "Failed to init client socket");
            }

            try {
                setOptions(_socket, type());
            }
            catch (...) {
                closeSocket(_socket);
                _socket = INVALID_SOCKET;
                throw;
            }

            const int r = connect(
                _socket,
                res->ai_addr,
                static_cast<int>(res->ai_addrlen)
            );
            if (r != SOCKET_ERROR) {
                break;
            }

            // The error has to be queried before closing the socket, which resets it
            const int error = SGCT_ERRNO;
            // Every attempt creates a new socket, so the failed one has to be closed
            closeSocket(_socket);
            _socket = INVALID_SOCKET;

#ifdef WIN32
            constexpr int ConnectionRefused = WSAECONNREFUSED;
#else // ^^^^ WIN32 // !WIN32 vvvv
            constexpr int ConnectionRefused = ECONNREFUSED;
#endif // WIN32
            if (error == ConnectionRefused) {
                Log::Debug("Waiting for connection...");
            }
            else {
                Log::Debug(std::format("Connect error code: {}", error));
            }
            // Wait for next attempt
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
}

Network::~Network() {
    closeNetwork();
}

void Network::initialize() {
    _mainThread = std::jthread([this]() { connectionHandler(); });
}

void Network::connectionHandler() {
    if (_isServer) {
        while (!_shouldTerminate) {
            if (!_isConnected) {
                // Start a new connection enabling the client to reconnect. Assigning the
                // new thread waits for the previous one to finish first
                _commThread = std::jthread([this]() {
                    try {
                        communicationHandler();
                    }
                    catch (const std::runtime_error& e) {
                        Log::Error(e.what());
                    }
                });
            }

            // Wait for signal until next iteration in loop. The termination is checked
            // while holding the mutex, as its notification would be lost if it happened
            // between the check and the wait, and the shutdown would wait forever
            std::unique_lock lock(_connectionMutex);
            if (!_shouldTerminate) {
                _startConnectionCond.wait(lock);
            }
        }
    }
    else {
        _commThread = std::jthread([this]() {
            try {
                communicationHandler();
            }
            catch (const std::runtime_error& e) {
                Log::Error(e.what());
            }
        });
    }

    Log::Info(std::format("Exiting connection handler for connection {}", _id));
}

int Network::port() const {
    return _port;
}

std::condition_variable& Network::startConnectionConditionVar() {
    return _startConnectionCond;
}

void Network::closeSocket(std::atomic<SGCT_SOCKET>& lSocket) {
    const std::unique_lock lock(_connectionMutex);
    // Resetting the socket prevents it from being closed a second time, at which point
    // the operating system might have reused it for a different connection already
    const SGCT_SOCKET socket = lSocket.exchange(INVALID_SOCKET);
    if (socket == INVALID_SOCKET) {
        return;
    }

#ifdef WIN32
    shutdown(socket, SD_BOTH);
#else // ^^^^ WIN32 // !WIN32 vvvv
    shutdown(socket, SHUT_RDWR);
#endif // WIN32

    // Invalidate and interrupt first, then let an in-flight send or poll
    // finish before the operating system can reuse the handle.
    const std::unique_lock sendLock(_sendMutex);
#ifdef WIN32
    closesocket(socket);
#else // ^^^^ WIN32 // !WIN32 vvvv
    close(socket);
#endif // WIN32
}

int Network::iterateFrameCounter() {
    _currentSendFrame = (_currentSendFrame + 1) % MaxNetworkSyncFrameNumber;
    _isUpdated = false;

    {
        const std::unique_lock lock(_connectionMutex);
        _timeStampSend = time();
    }

    return _currentSendFrame;
}

void Network::pushClientMessage() {
    // The servers' render function is locked until an ack message is received
    const int32_t currentFrame = iterateFrameCounter();

    std::array<std::byte, HeaderSize> data;
    writeHeader(data, DataId, currentFrame, 0);
    sendData(data);
}

int Network::sendFrameCurrent() const {
    return _currentSendFrame;
}

int Network::recvFrameCurrent() const {
    return _currentRecvFrame;
}

int Network::recvFramePrevious() const {
    return _previousRecvFrame;
}

double Network::loopTime() const {
    return _timeStampTotal;
}

bool Network::isUpdated() const {
    bool state = false;
    if (_isServer) {
        state = ClusterManager::instance().firmFrameLockSyncStatus() ?
            // Server sends first -> so on reply they should be equal
            (_currentRecvFrame == _currentSendFrame) :
            // Don't check if loose sync
            true;
    }
    else {
        state = ClusterManager::instance().firmFrameLockSyncStatus() ?
            // Clients receive first and then send so the prev should be equal to the send
            (_previousRecvFrame == _currentSendFrame) :
            // If loose sync just check if updated
            _isUpdated.load();
    }

    return (state && _isConnected);
}

void Network::setDecodeFunction(std::function<void(std::span<const std::byte>)> fn) {
    _decoderCallback = std::move(fn);
}

void Network::setPackageDecodeFunction(
                             std::function<void(std::span<const std::byte>, int, int)> fn)
{
    _packageDecoderCallback = std::move(fn);
}

void Network::setUpdateFunction(std::function<void(Network&)> fn) {
    _updateCallback = std::move(fn);
}

void Network::setConnectedFunction(std::function<void()> fn) {
    _connectedCallback = std::move(fn);
}

void Network::setAcknowledgeFunction(std::function<void(int, int)> fn) {
    _acknowledgeCallback = std::move(fn);
}

void Network::setConnectedStatus(bool state) {
    const std::unique_lock lock(_connectionMutex);
    _isConnected = state;
}

bool Network::isConnected() const {
    return _isConnected;
}

Network::ConnectionType Network::type() const {
    return _connectionType;
}

int Network::id() const {
    return _id;
}

bool Network::isServer() const {
    return _isServer;
}

void Network::setRecvFrame(int i) {
    _previousRecvFrame.store(_currentRecvFrame.load());
    _currentRecvFrame = i;
    _isUpdated = true;
    _timeStampTotal = time() - _timeStampSend;
}

void Network::updateBuffer(std::vector<char>& buffer, uint32_t reqSize,
                           uint32_t& currSize)
{
    // Only grow
    if (reqSize <= currSize) {
        return;
    }

    const std::unique_lock lock(_connectionMutex);
    buffer.resize(reqSize);
    currSize = reqSize;
}

int Network::readSyncMessage(std::array<char, HeaderSize>& header, int32_t& syncFrame,
                             uint32_t& dataSize, uint32_t& uncompressedDataSize)
{
    int iResult = receiveData(
        _socket, header.data(), static_cast<int>(HeaderSize), _shouldTerminate
    );

    if (iResult == static_cast<int>(HeaderSize)) {
        _headerId = header[0];
        if (_headerId == DataId) {
            syncFrame = readAt<int32_t>(header, FrameOffset);
            dataSize = readAt<uint32_t>(header, SizeOffset);
            uncompressedDataSize =
                readAt<uint32_t>(header, UncompressedSizeOffset);

            if (syncFrame < 0) {
                throw Err(
                    5010,
                    std::format(
                        "Error in sync frame {} for connection {}", syncFrame, _id
                    )
                );
            }

            // Resize buffer if needed
            updateBuffer(_recvBuffer, dataSize, _bufferSize);
            updateBuffer(
                _uncompressBuffer,
                uncompressedDataSize,
                _uncompressedBufferSize
            );
        }
    }

    // Get the data/message
    if (dataSize > 0) {
        iResult = receiveData(_socket, _recvBuffer.data(), dataSize, _shouldTerminate);
    }

    return iResult;
}

int Network::readDataTransferMessage(std::array<char, HeaderSize>& header,
                                     int32_t& packageId, uint32_t& dataSize,
                                     uint32_t& uncompressedDataSize)
{
    int iResult = receiveData(
        _socket, header.data(), static_cast<int>(HeaderSize), _shouldTerminate
    );

    if (iResult == static_cast<int>(HeaderSize)) {
        _headerId = header[0];
        if (_headerId == DataId) {
            packageId = readAt<int32_t>(header, FrameOffset);
            dataSize = readAt<uint32_t>(header, SizeOffset);
            uncompressedDataSize =
                readAt<uint32_t>(header, UncompressedSizeOffset);

            // Resize buffer if needed
            updateBuffer(_recvBuffer, dataSize, _bufferSize);
            updateBuffer(
                _uncompressBuffer,
                uncompressedDataSize,
                _uncompressedBufferSize
            );
        }
        else if (_headerId == Ack && _acknowledgeCallback != nullptr) {
            packageId = readAt<int32_t>(header, FrameOffset);
            _acknowledgeCallback(packageId, _id);
        }
    }

    // Get the data/message
    if (dataSize > 0 && packageId > -1) {
        iResult = receiveData(_socket, _recvBuffer.data(), dataSize, _shouldTerminate);
    }

    return iResult;
}

int Network::readExternalMessage() {
    return receiveSome(_socket, _recvBuffer.data(), _bufferSize, _shouldTerminate);
}

void Network::communicationHandler() {
    if (_shouldTerminate) {
        return;
    }

    // Listen for client if server
    if (_isServer) {
        Log::Info(
            std::format("Waiting for client {} to connect on port {}", _id, _port)
        );

        _socket = accept(_listenSocket, nullptr, nullptr);

#ifdef WIN32
        while (!_shouldTerminate && _socket == INVALID_SOCKET && SGCT_ERRNO == WSAEINTR) {
#else // ^^^^ WIN32 // !WIN32 vvvv
        while (!_shouldTerminate && _socket == INVALID_SOCKET && SGCT_ERRNO == EINTR) {
#endif // WIN32
            Log::Info(
                std::format("Re-accept after interrupted system on connection {}", _id)
            );
            _socket = accept(_listenSocket, nullptr, nullptr);
        }

        if (_socket == INVALID_SOCKET) {
            if (_shouldTerminate) {
                return; // Closing the listener interrupts accept.
            }
            Log::Error(
                std::format("Accept connection {} failed. Error: {}", _id, SGCT_ERRNO)
            );

            if (_updateCallback) {
                _updateCallback(*this);
            }
            return;
        }
    }

#ifdef WIN32
    // Only change connected sockets, leaving connect and accept blocking.
    u_long nonBlocking = 1;
    if (ioctlsocket(_socket, FIONBIO, &nonBlocking) == SOCKET_ERROR) {
        const int error = SGCT_ERRNO;
        closeSocket(_socket);
        throw Err(5015, std::format("Failed to set nonblocking mode: {}", error));
    }
#endif // WIN32

    {
        const std::unique_lock lock(_connectionMutex);
        if (_shouldTerminate) {
            return; // closeNetwork releases a socket accepted during shutdown.
        }
        _isConnected = true;
    }
    Log::Info(std::format("Connection {} established", _id));

    if (_updateCallback) {
        _updateCallback(*this);
    }

    // Init buffers
    std::array<char, HeaderSize> recvHeader;
    std::ranges::fill(recvHeader, DefaultId);

    {
        const std::unique_lock lock(_connectionMutex);
        _recvBuffer.resize(_bufferSize);
        _uncompressBuffer.resize(_uncompressedBufferSize);
    }

    // Receive data until the server closes the connection
    int iResult = 0;
    do {
        // Resize buffer request
        if (type() != ConnectionType::DataTransfer && _requestedSize > _bufferSize) {
            Log::Info(std::format(
                "Re-sizing buffer {} -> {}", _bufferSize, _requestedSize.load()
            ));
            updateBuffer(_recvBuffer, _requestedSize, _bufferSize);
        }
        int32_t packageId = -1;
        int32_t syncFrameNumber = -1;
        uint32_t dataSize = 0;
        uint32_t uncompressedDataSize = 0;

        _headerId = DefaultId;

        if (type() == ConnectionType::SyncConnection) {
            iResult = readSyncMessage(
                recvHeader,
                syncFrameNumber,
                dataSize,
                uncompressedDataSize
            );
        }
        else if (type() == ConnectionType::DataTransfer) {
            iResult = readDataTransferMessage(
                recvHeader,
                packageId,
                dataSize,
                uncompressedDataSize
            );
        }
        else {
            iResult = readExternalMessage();
        }

        if (_shouldTerminate) {
            break; // Local shutdown interrupted the read.
        }

        // Handle failed receive
        if (iResult == 0) {
            setConnectedStatus(false);
            Log::Info(std::format("TCP connection {} closed", _id));
        }
        else if (iResult < 0) {
            // The error must not skip the cleanup after the loop. Otherwise the number of
            // active connections would never be updated, which stalls the frame lock
            // until its timeout, and a client would not be able to reconnect
            const Error err = Err(
                5013,
                std::format("TCP connection {} receive failed: {}", _id, SGCT_ERRNO)
            );
            setConnectedStatus(false);
            Log::Error(err.what());
            break;
        }

        if (type() == ConnectionType::SyncConnection) {
            // Handle sync disconnect
            if (isDisconnectPackage(recvHeader.data())) {
                setConnectedStatus(false);

                // Terminate client only. The server only resets the connection,
                // allowing clients to connect.
                if (!_isServer) {
                    _shouldTerminate = true;
                }

                Log::Info(std::format("Client {} terminated connection", _id));
                break;
            }
            // Handle sync communication
            if (_headerId == DataId && iResult > 0) {
                {
                    // The callback is removed by the main thread in `initShutdown`
                    const std::unique_lock lock(_connectionMutex);
                    if (_decoderCallback && dataSize > 0) {
                        _decoderCallback(
                            std::as_bytes(std::span(_recvBuffer.data(), dataSize))
                        );
                    }
                }

                // The frame only counts as received once its data was handed over
                setRecvFrame(syncFrameNumber);
                NetworkManager::notifyAll();
            }
            else if (_headerId == ConnectedId && _connectedCallback) {
                _connectedCallback();
                NetworkManager::notifyAll();
            }
        }
        // Handle data transfer communication
        else if (type() == ConnectionType::DataTransfer) {
            // Disconnect if requested
            if (isDisconnectPackage(recvHeader.data())) {
                setConnectedStatus(false);
                Log::Info(std::format("File connection {} terminated", _id));
                break;
            }
            //  Handle communication
            else {
                // The package must not be decoded if the connection was closed before
                // all of its data was received
                if (_headerId == DataId && _packageDecoderCallback && dataSize > 0 &&
                    iResult > 0)
                {
                    _packageDecoderCallback(
                        std::as_bytes(std::span(_recvBuffer.data(), dataSize)),
                        packageId,
                        _id
                    );

                    // Send acknowledge
                    std::array<std::byte, HeaderSize> sendBuffer;
                    writeHeader(sendBuffer, Ack, packageId, 0);
                    sendData(sendBuffer);

                    {
                        // Clear the buffers
                        const std::unique_lock lock(_connectionMutex);

                        _recvBuffer.clear();
                        _uncompressBuffer.clear();

                        _bufferSize = 0;
                        _uncompressedBufferSize = 0;
                    }
                }
                else if (_headerId == ConnectedId && _connectedCallback) {
                    _connectedCallback();
                    NetworkManager::notifyAll();
                }
            }
        }
    } while (iResult > 0 || _isConnected);

    _recvBuffer.clear();
    _uncompressBuffer.clear();

    // Close socket; contains mutex
    closeSocket(_socket);

    if (_updateCallback) {
        _updateCallback(*this);
    }

    Log::Info(std::format("Node {} disconnected", _id));
}

void Network::sendData(std::span<const std::byte> data) const {
    ZoneScoped;

    using Clock = std::chrono::steady_clock;

#ifdef WIN32
    // The socket is nonblocking already
    constexpr int Flags = SendFlags;
    constexpr int WouldBlock = WSAEWOULDBLOCK;
    constexpr short Writable = POLLWRNORM;
#else // ^^^^ WIN32 // !WIN32 vvvv
    constexpr int Flags = SendFlags | MSG_DONTWAIT;
    constexpr int WouldBlock = EWOULDBLOCK;
    constexpr short Writable = POLLOUT;
#endif // WIN32

    // The connection status is sent from the communication threads while the main thread
    // sends the sync data. A message must not be interrupted by another message
    std::unique_lock lock(_sendMutex);

    Clock::time_point lastProgress = Clock::now();
    while (!data.empty() && !_shouldTerminate) {
        const long sentLen = static_cast<long>(send(
            _socket,
            reinterpret_cast<const char*>(data.data()),
            static_cast<int>(data.size()),
            Flags
        ));
        if (sentLen == SOCKET_ERROR) {
            const int error = SGCT_ERRNO;
            const bool isStuck =
                _isServer && Clock::now() - lastProgress > SendTimeout;
            if (error == WouldBlock && !isStuck && waitForSocket(_socket, Writable)) {
                continue;
            }
            if (_shouldTerminate) {
                return;
            }
            if (error == WouldBlock && isStuck) {
                // Closing the socket needs the mutex as well
                lock.unlock();
                disconnect();
                throw Err(5016, std::format(
                    "No data accepted for {} s. Disconnecting", SendTimeout.count()
                ));
            }
            throw Err(5014, std::format("Send data failed: {}", error));
        }
        data = data.subspan(static_cast<size_t>(sentLen));
        lastProgress = Clock::now();
    }
}

void Network::disconnect() const {
    // Only interrupts the socket. The communication thread notices it and cleans up. The
    // mutex keeps the handle valid
    const std::unique_lock lock(_connectionMutex);
    const SGCT_SOCKET socket = _socket.load();
    if (socket == INVALID_SOCKET) {
        return;
    }
#ifdef WIN32
    shutdown(socket, SD_BOTH);
#else // ^^^^ WIN32 // !WIN32 vvvv
    shutdown(socket, SHUT_RDWR);
#endif // WIN32
}

void Network::closeNetwork() {
    ZoneScoped;

    // Release conditions
    NetworkManager::notifyAll();
    _startConnectionCond.notify_all();

    // The connection handler replaces the communication thread, so it has to be finished
    // first. Afterwards, no other thread accesses the communication thread anymore
    if (_mainThread.joinable()) {
        _mainThread.join();
    }
    if (_commThread.joinable()) {
        _commThread.join();
    }

    // Also cover shutdown before the receive thread starts or finishes accepting.
    closeSocket(_socket);

    // The callbacks are used by the threads, so they can only be removed after the
    // threads have finished
    _decoderCallback = nullptr;
    _updateCallback = nullptr;
    _connectedCallback = nullptr;
    _acknowledgeCallback = nullptr;
    _packageDecoderCallback = nullptr;

    Log::Info(std::format("Connection {} successfully terminated", _id));
}

void Network::initShutdown() {
    ZoneScoped;

    Log::Info(std::format("Closing connection {}", _id));

    bool failedToSend = false;
    {
        const std::unique_lock lock(_connectionMutex);
        _decoderCallback = nullptr;

        // A disconnect is best effort. Never wait behind a stalled sender or
        // interleave the header with an in-flight message.
        const std::unique_lock sendLock(_sendMutex, std::try_to_lock);
        _shouldTerminate = true;
        const SGCT_SOCKET socket = _socket.load();
        if (sendLock && _isConnected && socket != INVALID_SOCKET) {
            constexpr std::array<char, HeaderSize> GameOver = {
                DisconnectId, 24, '\r', '\n', 27, '\r', '\n', '\0',
                DefaultId, DefaultId, DefaultId, DefaultId, DefaultId
            };
#ifdef WIN32
            constexpr int Flags = SendFlags;
#else // ^^^^ WIN32 // !WIN32 vvvv
            constexpr int Flags = SendFlags | MSG_DONTWAIT;
#endif // WIN32
            constexpr int Size = static_cast<int>(HeaderSize);
            failedToSend = send(socket, GameOver.data(), Size, Flags) != Size;
        }
        _isConnected = false;

        // Keep the handle valid until the communication thread finishes.
        if (socket != INVALID_SOCKET) {
#ifdef WIN32
            shutdown(socket, SD_BOTH);
#else // ^^^^ WIN32 // !WIN32 vvvv
            shutdown(socket, SHUT_RDWR);
#endif // WIN32
        }
    }
    if (failedToSend) {
        Log::Warning(std::format(
            "Could not send disconnect message on connection {}", _id
        ));
    }

    // Wake up the connection handler thread (in order to finish)
    if (_isServer) {
        _startConnectionCond.notify_all();
    }

    closeSocket(_listenSocket);
}

} // namespace sgct
