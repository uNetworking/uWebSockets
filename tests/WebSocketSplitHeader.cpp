#include "../src/App.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <unistd.h>

#include <csignal>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

/* A frame header with a 16 or 64 bit length can arrive split over two reads. The header is then
 * parsed again once the rest has arrived, which must not count RSV1 twice. Each case sends its
 * bytes in two parts on a new connection and checks which messages the server emitted before
 * the connection ended. */

struct PerSocketData {};

static std::vector<std::string> messages;

/* A masked client frame with an all-zero mask, so the payload goes as is */
static std::string frame(unsigned char firstByte, std::string payload) {
    std::string header(1, (char) firstByte);
    if (payload.length() < 126) {
        header += (char) (0x80 | payload.length());
    } else if (payload.length() <= UINT16_MAX) {
        header += (char) (0x80 | 126);
        for (int shift = 8; shift >= 0; shift -= 8) {
            header += (char) ((payload.length() >> shift) & 0xff);
        }
    } else {
        header += (char) (0x80 | 127);
        for (int shift = 56; shift >= 0; shift -= 8) {
            header += (char) ((payload.length() >> shift) & 0xff);
        }
    }
    return header + std::string(4, '\0') + payload;
}

/* Sends the frames and reads until the server closes the connection */
static bool closedByServer(int port, std::string frames, size_t split) {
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
                          "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n"
                          "Sec-WebSocket-Extensions: permessage-deflate\r\n\r\n";
    ::send(fd, upgrade.data(), upgrade.size(), 0);
    std::string head;
    char c;
    while (head.find("\r\n\r\n") == std::string::npos && ::recv(fd, &c, 1, 0) == 1) {
        head += c;
    }

    /* Send the bytes in two parts, so that the server reads them separately */
    int noDelay = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
    ::send(fd, frames.data(), split, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    ::send(fd, frames.data() + split, frames.size() - split, 0);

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
        .compression = uWS::SHARED_COMPRESSOR,
        .maxPayloadLength = 100000,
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
        size_t split;
        std::vector<std::string> expected;
    };

    std::string closeFrame = frame(0x88, "\x03\xe8");

    /* A DEFLATE stored block (BFINAL 0) holding up to 65535 bytes, which inflates to the text itself */
    auto stored = [](std::string text) {
        size_t length = text.length();
        return std::string(1, '\0') + (char) (length & 0xff) + (char) (length >> 8) + (char) (~length & 0xff) + (char) ((~length >> 8) & 0xff) + text;
    };
    /* The first byte of the empty stored block that a sync flush ends with; the receiver appends the other four */
    std::string flushed(1, '\0');
    std::string medium(200, 'm'), large(40000, 'l');

    std::vector<Case> cases = {
        /* The 16 bit length header is 8 bytes from a client, split it after 6 and after 7 */
        {"compressed, 16 bit length, split after 6", frame(0xc1, stored(medium) + flushed) + closeFrame, 6, {"1:" + medium}},
        {"compressed, 16 bit length, split after 7", frame(0xc1, stored(medium) + flushed) + closeFrame, 7, {"1:" + medium}},
        {"uncompressed, 16 bit length, split after 7", frame(0x81, medium) + closeFrame, 7, {"1:" + medium}},
        /* The 64 bit length header is 14 bytes from a client */
        {"compressed, 64 bit length, split after 10", frame(0xc1, stored(large) + stored(large) + flushed) + closeFrame, 10, {"1:" + large + large}},
        {"compressed, 64 bit length, split after 13", frame(0xc1, stored(large) + stored(large) + flushed) + closeFrame, 13, {"1:" + large + large}}
    };

    int failures = 0;
    uWS::Loop *loop = uWS::Loop::get();
    std::thread client([&]() {
        for (auto &testCase : cases) {
            bool closed = closedByServer(port, testCase.frames, testCase.split);
            /* The server emits messages before it closes the connection */
            loop->defer([&testCase, &failures, closed]() {
                if (!closed || messages != testCase.expected) {
                    std::cerr << "FAIL " << testCase.name << ": closed " << closed << ", messages:";
                    for (auto &m : messages) {
                        std::cerr << " " << m.substr(0, 10) << "... (" << m.length() << " bytes)";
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
