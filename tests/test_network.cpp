/*****************************************************************************************
 * SGCT                                                                                  *
 * Simple Graphics Cluster Toolkit                                                       *
 *                                                                                       *
 * Copyright (c) 2012-2026                                                               *
 * For conditions of distribution and use, see copyright notice in LICENSE.md             *
 ****************************************************************************************/

#include <catch2/catch_test_macros.hpp>

#include <sgct/network.h>
#include <winsock2.h>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

using namespace sgct;
using namespace std::chrono_literals;

namespace {
    struct Winsock {
        Winsock() {
            WSADATA data;
            REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
        }
        ~Winsock() { WSACleanup(); }
    };

    struct Socket {
        SOCKET handle;
        ~Socket() { closesocket(handle); }
    };
} // namespace

TEST_CASE("Network: Shutdown does not wait for the peer to close", "[network]") {
    const Winsock winsock;
    const Socket listener{ socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) };
    REQUIRE(listener.handle != INVALID_SOCKET);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    auto* addr = reinterpret_cast<sockaddr*>(&address);
    int size = sizeof(address);
    REQUIRE(bind(listener.handle, addr, size) == 0);
    REQUIRE(getsockname(listener.handle, addr, &size) == 0);
    REQUIRE(listen(listener.handle, 1) == 0);

    std::promise<void> connected;
    auto client = std::make_unique<Network>(
        ntohs(address.sin_port), "127.0.0.1", false, Network::ConnectionType::DataTransfer
    );
    const Socket peer{ accept(listener.handle, nullptr, nullptr) };
    REQUIRE(peer.handle != INVALID_SOCKET);
    client->setConnectedFunction([&connected] { connected.set_value(); });
    client->initialize();

    // Split a handshake across idle waits, then send just one byte of the next
    // header. Leave the connection open without sending or reading anything else.
    char message[Network::HeaderSize + 1] = { Network::ConnectedId };
    message[Network::HeaderSize] = Network::DataId;
    REQUIRE(send(peer.handle, message, 1, 0) == 1);
    std::this_thread::sleep_for(250ms);
    constexpr int Rest = static_cast<int>(sizeof(message)) - 1;
    REQUIRE(send(peer.handle, message + 1, Rest, 0) == Rest);
    REQUIRE(connected.get_future().wait_for(2s) == std::future_status::ready);

    std::future<void> sender;
    SECTION("Incomplete receive") {
        std::this_thread::sleep_for(100ms);
    }
    SECTION("Stalled send and incomplete receive") {
        sender = std::async(std::launch::async, [&client] {
            // Winsock can queue one large write even with a full receive window.
            const std::vector<std::byte> bytes(64 * 1024);
            for (int i = 0; i < 1024 && client->isConnected(); ++i) {
                client->sendData(bytes);
            }
        });
        WSAPOLLFD fd = { peer.handle, POLLRDNORM, 0 };
        CHECK(WSAPoll(&fd, 1, 2000) == 1);
        CHECK(sender.wait_for(100ms) == std::future_status::timeout);
    }

    auto closing = std::async(std::launch::async, [&] {
        client->initShutdown();
        if (sender.valid()) {
            sender.get();
        }
        client.reset();
    });
    const auto status = closing.wait_for(2s);
    // Release blocked I/O on regression so failure does not hang the test suite.
    shutdown(peer.handle, SD_BOTH);
    closing.get();
    CHECK(status == std::future_status::ready);
}
