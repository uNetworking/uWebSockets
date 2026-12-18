#include <iostream>
#include <cassert>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "../src/WebSocketProtocol.h"

/* RFC 6455 5.1: a client masks every frame it sends and a server masks none of
 * its own, and the receiver fails the connection on a frame masked the other way. */

/* Every fragment the parser hands up, complete message or not */
static std::vector<std::string> fragments;
static bool failed;

template <bool isServer>
struct Impl {
    static bool refusePayloadLength(uint64_t length, uWS::WebSocketState<isServer> *, void *) {
        return length > 16000;
    }

    static bool setCompressed(uWS::WebSocketState<isServer> *, void *) {
        return false;
    }

    static void forceClose(uWS::WebSocketState<isServer> *, void *, std::string_view reason = {}) {
        assert(reason == uWS::ERR_PROTOCOL);
        failed = true;
    }

    static bool handleFragment(char *data, size_t length, unsigned int /*remainingBytes*/, int /*opCode*/, bool /*fin*/, uWS::WebSocketState<isServer> *, void *) {
        fragments.emplace_back(data, length);
        return false;
    }
};

/* The parser unmasks in place in eight byte steps, steps back over any spill and
 * reads past the frame, so give it the same padded, writable buffer uSockets does */
template <bool isServer>
static void consume(std::string_view frames) {
    typedef uWS::WebSocketProtocol<isServer, Impl<isServer>> Protocol;

    fragments.clear();
    failed = false;

    std::vector<char> buffer((size_t) Protocol::CONSUME_PRE_PADDING + frames.length() + LIBUS_RECV_BUFFER_PADDING);
    memcpy(buffer.data() + Protocol::CONSUME_PRE_PADDING, frames.data(), frames.length());

    uWS::WebSocketState<isServer> state;
    Protocol::consume(buffer.data() + Protocol::CONSUME_PRE_PADDING, (unsigned int) frames.length(), &state, nullptr);
}

static std::string frame(unsigned char first, std::string_view payload, bool masked) {
    std::string f;
    f += (char) first;
    f += (char) ((masked ? 128 : 0) | (payload.length() < 126 ? payload.length() : 126));
    if (payload.length() >= 126) {
        f += (char) (payload.length() >> 8);
        f += (char) (payload.length() & 0xff);
    }
    if (masked) {
        const char mask[4] = {0x37, (char) 0xfa, 0x21, 0x3d};
        f.append(mask, 4);
        for (size_t i = 0; i < payload.length(); i++) {
            f += (char) (payload[i] ^ mask[i % 4]);
        }
    } else {
        f += payload;
    }
    return f;
}

int main() {

    /* A server fails the connection on an unmasked text, binary, ping, pong or close frame */
    for (unsigned char first : {0x81, 0x82, 0x89, 0x8a, 0x88}) {
        consume<true>(frame(first, "hello", false));
        assert(failed);
        assert(fragments.empty());
    }

    {
        /* Without the mask bit the first four payload bytes are read as the mask and the
         * frame is four bytes short, so the parser took the head of the next frame as
         * payload and handed up bytes the client never sent as a message */
        consume<true>(frame(0x81, "0123456789", false) + frame(0x81, "second", true));
        assert(failed);
        assert(fragments.empty());
    }

    {
        /* Masked frames are unchanged */
        consume<true>(frame(0x81, "first", true) + frame(0x82, "second", true) + frame(0x89, "ping", true));
        assert(!failed);
        assert(fragments.size() == 3);
        assert(fragments[0] == "first" && fragments[1] == "second" && fragments[2] == "ping");
    }

    {
        /* Masked fragments are unchanged */
        consume<true>(frame(0x01, "frag", true) + frame(0x80, "ment", true));
        assert(!failed);
        assert(fragments.size() == 2);
        assert(fragments[0] == "frag" && fragments[1] == "ment");
    }

    {
        /* A masked frame with a 16 bit length is unchanged */
        std::string payload(126, 'x');
        consume<true>(frame(0x82, payload, true));
        assert(!failed);
        assert(fragments.size() == 1);
        assert(fragments[0] == payload);
    }

    {
        /* A client fails the connection on a masked frame from the server */
        consume<false>(frame(0x81, "hello", true));
        assert(failed);
        assert(fragments.empty());
    }

    {
        /* Unmasked frames from the server are unchanged */
        consume<false>(frame(0x81, "hello", false) + frame(0x8a, "pong", false));
        assert(!failed);
        assert(fragments.size() == 2);
        assert(fragments[0] == "hello" && fragments[1] == "pong");
    }

    return 0;
}
