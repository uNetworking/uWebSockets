#include "../src/App.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

/* Regression test for issue #1704: a socket that upgrades to WebSocket must
 * emit the filter decrement exactly once, after the WebSocket open event.
 * Plain HTTP connections keep emitting open followed by close. */

struct PerSocketData {};

static std::mutex eventsMutex;
static std::vector<std::string> events;

static void record(const char *event) {
    std::lock_guard<std::mutex> lock(eventsMutex);
    events.emplace_back(event);
}

static bool waitForEvents(size_t count) {
    for (int i = 0; i < 400; i++) {
        {
            std::lock_guard<std::mutex> lock(eventsMutex);
            if (events.size() >= count) {
                return true;
            }
        }
        usleep(5000);
    }
    return false;
}

static int connectTo(int port) {
    int fd = (int) ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        std::cerr << "socket failed: " << std::strerror(errno) << std::endl;
        std::abort();
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t) port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int connected = -1;
    for (int i = 0; i < 50; i++) {
        connected = ::connect(fd, (sockaddr *) &addr, sizeof(addr));
        if (connected == 0) {
            break;
        }
        ::close(fd);
        fd = (int) ::socket(AF_INET, SOCK_STREAM, 0);
        usleep(10000);
    }
    if (connected != 0) {
        std::cerr << "connect failed: " << std::strerror(errno) << std::endl;
        std::abort();
    }

    timeval tv{};
    tv.tv_sec = 2;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

static void sendAll(int fd, std::string_view data) {
    if (::send(fd, data.data(), data.size(), 0) != (ssize_t) data.size()) {
        std::cerr << "send failed: " << std::strerror(errno) << std::endl;
        std::abort();
    }
}

static std::string readHead(int fd) {
    std::string head;
    char buf[2048];
    while (head.find("\r\n\r\n") == std::string::npos) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            std::cerr << "connection closed before response headers" << std::endl;
            std::abort();
        }
        head.append(buf, (size_t) n);
    }
    return head;
}

static void expectEvents(const char *what, const std::vector<std::string> &expected, std::atomic<bool> &failed) {
    std::vector<std::string> actual;
    {
        std::lock_guard<std::mutex> lock(eventsMutex);
        actual = std::move(events);
        events.clear();
    }
    if (actual != expected) {
        failed.store(true);
        std::cerr << what << " unexpected filter/websocket events\nexpected:";
        for (const auto &event : expected) {
            std::cerr << " [" << event << "]";
        }
        std::cerr << "\nactual:  ";
        for (const auto &event : actual) {
            std::cerr << " [" << event << "]";
        }
        std::cerr << std::endl;
        return;
    }
    std::cout << "OK " << what << std::endl;
}

static void runClient(int port, uWS::Loop *loop, us_listen_socket_t **listenSocket, std::atomic<bool> &failed) {
    /* Plain HTTP: open then close. */
    {
        int fd = connectTo(port);
        sendAll(fd, "GET /plain HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
        readHead(fd);
        /* Read the body and the server initiated close. */
        char buf[256];
        while (::recv(fd, buf, sizeof(buf), 0) > 0) {
        }
        ::close(fd);
    }
    if (!waitForEvents(2)) {
        failed.store(true);
        std::cerr << "plain HTTP request did not emit filter open and close" << std::endl;
    }
    expectEvents("plain HTTP", {"filter open", "filter close"}, failed);

    /* WebSocket upgrade: open, WebSocket open, filter decrement, WebSocket close. */
    {
        int fd = connectTo(port);
        sendAll(fd,
                "GET /ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n");
        std::string head = readHead(fd);
        if (head.find("101 Switching Protocols") == std::string::npos) {
            failed.store(true);
            std::cerr << "websocket upgrade was not answered with 101" << std::endl;
        }
        if (!waitForEvents(3)) {
            failed.store(true);
            std::cerr << "websocket upgrade did not emit filter open, ws open and filter decrement" << std::endl;
        }
        /* Closing the TCP connection emits the WebSocket close event and must not
         * emit another filter decrement. */
        ::close(fd);
        if (!waitForEvents(4)) {
            failed.store(true);
            std::cerr << "websocket close was not emitted" << std::endl;
        }
        /* Give any stray filter events time to arrive. */
        usleep(50000);
    }
    expectEvents("websocket upgrade", {"filter open", "ws open", "filter close", "ws close"}, failed);

    loop->defer([listenSocket]() {
        us_listen_socket_close(0, *listenSocket);
    });
}

int main() {
    signal(SIGPIPE, SIG_IGN);
    us_listen_socket_t *listenSocket = nullptr;
    int port = 0;
    std::atomic<bool> failed{false};

    uWS::App app;
    app.filter([](auto *, int count) {
        record(count > 0 ? "filter open" : "filter close");
    }).ws<PerSocketData>("/*", {
        .open = [](auto *) {
            record("ws open");
        },
        .close = [](auto *, int, std::string_view) {
            record("ws close");
        }
    }).get("/plain", [](auto *res, auto *) {
        res->end("ok");
    }).listen(0, [&](auto *token) {
        listenSocket = token;
        port = us_socket_local_port(0, (us_socket_t *) token);
    });

    if (!listenSocket) {
        std::cerr << "listen failed" << std::endl;
        return 1;
    }

    std::thread client(runClient, port, uWS::Loop::get(), &listenSocket, std::ref(failed));
    app.run();
    client.join();

    if (failed) {
        std::cerr << "FAIL" << std::endl;
        return 1;
    }
    std::cout << "ALL PASS" << std::endl;
    return 0;
}
