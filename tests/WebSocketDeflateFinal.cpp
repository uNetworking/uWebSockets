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

/* A message may be compressed into DEFLATE blocks with BFINAL set (RFC 7692, section 7.2.3.4).
 * Each case sends its frames on a new connection and checks which messages the server emitted
 * before the connection ended, with a shared and with a dedicated (context takeover) decompressor. */

struct PerSocketData {};

static std::vector<std::string> messages;

/* A masked client frame with an all-zero mask, so the payload goes as is */
static std::string frame(unsigned char firstByte, std::string payload) {
    return std::string(1, (char) firstByte) + (char) (0x80 | payload.length()) + std::string(4, '\0') + payload;
}

/* Sends the frames and reads until the server closes the connection */
static bool closedByServer(int port, std::string path, std::string frames) {
    int fd = (int) ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t) port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, (sockaddr *) &addr, sizeof(addr)) != 0) {
        std::cerr << "connect failed" << std::endl;
        std::abort();
    }

    std::string upgrade = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n"
                          "Sec-WebSocket-Extensions: permessage-deflate\r\n\r\n";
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

    auto message = [](auto *, std::string_view message, uWS::OpCode opCode) {
        messages.push_back(std::to_string((int) opCode) + ":" + std::string(message));
    };

    uWS::App app;
    app.ws<PerSocketData>("/shared", {
        .compression = uWS::CompressOptions(uWS::SHARED_COMPRESSOR | uWS::SHARED_DECOMPRESSOR),
        .message = message
    }).ws<PerSocketData>("/dedicated", {
        .compression = uWS::CompressOptions(uWS::SHARED_COMPRESSOR | uWS::DEDICATED_DECOMPRESSOR),
        .message = message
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
        std::string path;
        std::string frames;
        std::vector<std::string> expected;
    };

    std::string closeFrame = frame(0x88, "\x03\xe8");

    /* "Hello" in a DEFLATE block with BFINAL set, followed by an empty octet, as in RFC 7692, section 7.2.3.4 */
    std::string hello("\xf3\x48\xcd\xc9\xc9\x07\x00\x00", 8);
    /* "Hello" again, with BFINAL set, as a back reference into the sliding window of the previous message */
    std::string helloAgain("\xf3\x00\x11\x00\x00", 5);
    /* "Hello" once more, with a sync flush and the trailing 00 00 ff ff removed, also a back reference */
    std::string helloSyncFlush("\x02\x13\x00\x00", 4);

    std::vector<Case> cases = {
        {"shared decompressor", "/shared", frame(0xc1, hello) + frame(0xc1, hello) + closeFrame, {"1:Hello", "1:Hello"}},
        {"shared decompressor, fragmented", "/shared", frame(0x41, hello.substr(0, 3)) + frame(0x80, hello.substr(3)) + closeFrame, {"1:Hello"}},
        {"dedicated decompressor", "/dedicated", frame(0xc1, hello) + frame(0xc1, helloAgain) + frame(0xc1, helloSyncFlush) + closeFrame, {"1:Hello", "1:Hello", "1:Hello"}}
    };

    int failures = 0;
    uWS::Loop *loop = uWS::Loop::get();
    std::thread client([&]() {
        for (auto &testCase : cases) {
            bool closed = closedByServer(port, testCase.path, testCase.frames);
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
