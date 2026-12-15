#include "../src/App.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <csignal>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

/* A data frame that is not a continuation must not start while a fragmented message
 * is still in progress (RFC 6455, section 5.4). Each case sends its frames on a new
 * connection and checks which messages the server emitted before the connection ended. */

struct PerSocketData {};

static std::vector<std::string> messages;

/* A masked client frame with an all-zero mask, so the payload goes as is */
static std::string frame(unsigned char firstByte, std::string payload) {
    return std::string(1, (char) firstByte) + (char) (0x80 | payload.length()) + std::string(4, '\0') + payload;
}

/* Sends the frames and reads until the server closes the connection */
static bool closedByServer(int port, std::string frames) {
    int fd = (int) ::socket(AF_INET, SOCK_STREAM, 0);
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

    ::send(fd, frames.data(), frames.size(), 0);

    timeval tv{};
    tv.tv_sec = 2;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char buf[1024];
    ssize_t n;
    while ((n = ::recv(fd, buf, sizeof(buf), 0)) > 0) {}
    ::close(fd);
    return n == 0;
}

int main() {
    signal(SIGPIPE, SIG_IGN);
    us_listen_socket_t *listenSocket = nullptr;
    int port = 0;

    uWS::App app;
    app.ws<PerSocketData>("/*", {
        .message = [](auto *, std::string_view message, uWS::OpCode opCode) {
            messages.push_back(std::to_string((int) opCode) + ":" + std::string(message));
        }
    }).listen(0, [&](auto *token) {
        listenSocket = token;
        port = us_socket_local_port(0, (us_socket_t *) token);
    });

    if (!listenSocket) {
        std::cerr << "listen failed" << std::endl;
        return 1;
    }

    struct Case {
        const char *name;
        std::string frames;
        std::vector<std::string> expected;
    };

    std::string closeFrame = frame(0x88, "\x03\xe8");

    std::vector<Case> cases = {
        /* Valid: a PING between the fragments of a text message */
        {"text, ping, continuation", frame(0x01, "ab") + frame(0x89, "p") + frame(0x80, "cd") + closeFrame, {"1:abcd"}},
        /* Invalid: a binary frame inside a fragmented text message */
        {"text, binary", frame(0x01, "ab") + frame(0x82, "cd") + closeFrame, {}},
        /* Invalid: a new text frame inside a fragmented text message, after a PING */
        {"text, ping, text", frame(0x01, "ab") + frame(0x89, "p") + frame(0x81, "cd") + closeFrame, {}},
        /* Invalid: a new text frame inside a fragmented binary message */
        {"binary, text", frame(0x02, "ab") + frame(0x81, "cd") + closeFrame, {}}
    };

    int failures = 0;
    uWS::Loop *loop = uWS::Loop::get();
    std::thread client([&]() {
        for (auto &testCase : cases) {
            bool closed = closedByServer(port, testCase.frames);
            /* The server emits messages before it closes the connection */
            loop->defer([&testCase, &failures, closed]() {
                if (!closed || messages != testCase.expected) {
                    std::cerr << "FAIL " << testCase.name << ": closed " << closed << ", messages:";
                    for (auto &m : messages) {
                        std::cerr << " " << m;
                    }
                    std::cerr << std::endl;
                    failures++;
                }
                messages.clear();
            });
        }
        loop->defer([&]() {
            us_listen_socket_close(0, listenSocket);
        });
    });

    app.run();
    client.join();

    if (failures) {
        return 1;
    }
    std::cout << "ALL PASS" << std::endl;
    return 0;
}
