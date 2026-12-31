#include "../src/App.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <csignal>
#include <iostream>
#include <string>
#include <thread>

/* A server that ends a socket holding more backpressure than maxBackpressure. The client reads
 * slowly but does read, so it must get every queued message, then the close frame, then FIN. */

struct PerSocketData {};

/* Bigger than the cork buffer, so that sends go straight to the socket and uncork it */
static const size_t MESSAGE_SIZE = 64 * 1024;
static const unsigned int MAX_BACKPRESSURE = 16 * 1024;

static std::string received;

static void readAll(int port) {
    int fd = (int) ::socket(AF_INET, SOCK_STREAM, 0);
    int small = 4096;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t) port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, (sockaddr *) &addr, sizeof(addr)) != 0) {
        std::cerr << "connect failed" << std::endl;
        std::abort();
    }

    std::string upgrade = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
    ::send(fd, upgrade.data(), upgrade.size(), 0);
    std::string head;
    char c;
    while (head.find("\r\n\r\n") == std::string::npos && ::recv(fd, &c, 1, 0) == 1) {
        head += c;
    }

    /* Let the server queue its messages and end the socket before we start reading */
    usleep(300000);

    static char buf[64 * 1024];
    ssize_t length;
    while ((length = ::recv(fd, buf, sizeof(buf), 0)) > 0) {
        received.append(buf, (size_t) length);
    }
    ::close(fd);
}

/* Ends from inside a handler (corked) or from the loop (not corked) */
static bool run(bool corked) {
    received.clear();
    us_listen_socket_t *listenSocket = nullptr;
    int port = 0;
    int accepted = 0, closes = 0, dropped = 0;

    auto fillAndEnd = [&accepted](auto *ws) {
        std::string message(MESSAGE_SIZE, 'm');
        while (ws->getBufferedAmount() <= MAX_BACKPRESSURE) {
            ws->send(message, uWS::OpCode::BINARY);
            accepted++;
        }
        ws->end(1001, "bye");
    };

    uWS::App app;
    app.ws<PerSocketData>("/*", {
        .maxBackpressure = MAX_BACKPRESSURE,
        .open = [&](auto *ws) {
            if (corked) {
                fillAndEnd(ws);
            } else {
                uWS::Loop::get()->defer([ws, &fillAndEnd]() {
                    fillAndEnd(ws);
                });
            }
        },
        .dropped = [&](auto *, std::string_view, uWS::OpCode) {
            dropped++;
        },
        .close = [&](auto *, int, std::string_view) {
            closes++;
            us_listen_socket_close(0, listenSocket);
        }
    }).listen(0, [&](auto *token) {
        listenSocket = token;
        port = us_socket_local_port(0, (us_socket_t *) token);
    });

    if (!listenSocket) {
        std::cerr << "listen failed" << std::endl;
        return false;
    }

    std::thread client(readAll, port);
    app.run();
    client.join();

    /* 1001 followed by the reason */
    const std::string closeFrame("\x88\x05\x03\xe9" "bye", 7);
    /* A 64 KB message has a 10 byte header */
    size_t expected = (size_t) accepted * (MESSAGE_SIZE + 10) + closeFrame.length();
    bool gotClose = received.length() >= closeFrame.length()
        && received.compare(received.length() - closeFrame.length(), closeFrame.length(), closeFrame) == 0;

    bool ok = received.length() == expected && gotClose && closes == 1 && !dropped;
    std::cout << (corked ? "corked" : "not corked") << ": accepted " << accepted << " messages, received "
        << received.length() << " of " << expected << " bytes, close frame: " << gotClose
        << ", closes: " << closes << ", dropped: " << dropped << std::endl;
    return ok;
}

int main() {
    signal(SIGPIPE, SIG_IGN);

    bool ok = run(false);
    ok = run(true) && ok;
    if (!ok) {
        return 1;
    }
    std::cout << "ALL PASS" << std::endl;
    return 0;
}
