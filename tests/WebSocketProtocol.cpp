#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "../src/WebSocketProtocol.h"

/* Whatever the parser hands up, so frame sequences can be checked without a socket */
struct Fragment {
    std::string data;
    int opCode;
    bool fin;
};

static std::vector<Fragment> fragments;
static std::vector<std::string_view> closes;

struct TestImpl {
    static bool setCompressed(uWS::WebSocketState<true> *, void *) {
        return false;
    }

    static void forceClose(uWS::WebSocketState<true> *, void *, std::string_view reason = {}) {
        closes.push_back(reason);
    }

    static bool refusePayloadLength(uint64_t length, uWS::WebSocketState<true> *, void *) {
        return length > 1024;
    }

    static bool handleFragment(char *data, size_t length, unsigned int /*remainingBytes*/, int opCode, bool fin, uWS::WebSocketState<true> *, void *) {
        fragments.push_back({std::string(data, length), opCode, fin});
        return false;
    }
};

typedef uWS::WebSocketProtocol<true, TestImpl> Parser;

/* One masked frame, as a client sends it */
static std::string frame(unsigned char opCode, bool fin, std::string_view payload) {
    const char mask[4] = {0x37, (char) 0xfa, 0x21, 0x3d};

    std::string f;
    f += (char) ((fin ? 128 : 0) | opCode);
    f += (char) (0x80 | payload.length());
    f.append(mask, 4);
    for (size_t i = 0; i < payload.length(); i++) {
        f += (char) (payload[i] ^ mask[i % 4]);
    }
    return f;
}

/* consume unmasks in place and reads past the frames, so pad both ends */
static void consume(std::string frames) {
    std::string buffer((size_t) Parser::CONSUME_PRE_PADDING, '\0');
    buffer += frames;
    buffer.append(LIBUS_RECV_BUFFER_PADDING, '\0');

    fragments.clear();
    closes.clear();

    uWS::WebSocketState<true> state;
    Parser::consume(buffer.data() + Parser::CONSUME_PRE_PADDING, (unsigned int) frames.length(), &state, (void *) 1);
}

int main() {
    struct Case {
        const char *name;
        std::string frames;
        size_t fragments;
    };

    /* RFC 6455 5.4: a data frame must not start while a fragmented message is incomplete */
    Case rejected[] = {
        {"text fragment then text", frame(1, false, "A") + frame(1, true, "B"), 0},
        {"text fragment then binary", frame(1, false, "A") + frame(2, true, "B"), 0},
        {"text fragment, ping, then text", frame(1, false, "A") + frame(9, true, "p") + frame(1, true, "B"), 0},
        {"binary fragment, pong, then binary", frame(2, false, "A") + frame(10, true, "p") + frame(2, true, "B"), 0}
    };

    for (Case &c : rejected) {
        consume(c.frames);
        if (closes.size() != 1 || closes[0] != uWS::ERR_PROTOCOL) {
            std::cerr << c.name << " expected one protocol error, got " << closes.size() << std::endl;
            return 1;
        }
    }

    /* Everything RFC 6455 does allow still parses as before */
    Case accepted[] = {
        {"two unfragmented messages", frame(1, true, "A") + frame(2, true, "B"), 2},
        {"text fragmented in two", frame(1, false, "A") + frame(0, true, "B"), 2},
        {"ping between fragments", frame(1, false, "A") + frame(9, true, "p") + frame(0, true, "B"), 3},
        {"fragmented message then a new one", frame(1, false, "A") + frame(0, true, "B") + frame(2, true, "C"), 3},
        {"close while a message is incomplete", frame(1, false, "A") + frame(8, true, ""), 2}
    };

    for (Case &c : accepted) {
        consume(c.frames);
        if (closes.size() || fragments.size() != c.fragments) {
            std::cerr << c.name << " expected " << c.fragments << " fragments and no error, got "
                      << fragments.size() << " and " << closes.size() << std::endl;
            return 1;
        }
    }

    std::cout << "WEBSOCKETPROTOCOL DONE" << std::endl;
}
