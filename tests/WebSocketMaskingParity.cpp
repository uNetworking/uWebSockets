#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

#include "../src/WebSocketProtocol.h"

struct CaptureImpl {
    static std::vector<std::vector<unsigned char>> messages;
    static std::vector<unsigned char> current;
    static int closeCount;

    static bool refusePayloadLength(uint64_t, uWS::WebSocketState<true> *, void *) {
        return false;
    }
    static bool setCompressed(uWS::WebSocketState<true> *, void *) {
        return true;
    }
    static void forceClose(uWS::WebSocketState<true> *, void *, std::string_view = {}) {
        closeCount++;
    }
    static bool handleFragment(char *data, size_t length, unsigned int remainingBytes, int, bool fin, uWS::WebSocketState<true> *, void *) {
        current.insert(current.end(), (unsigned char *) data, (unsigned char *) data + length);
        if (remainingBytes == 0 && fin) {
            messages.push_back(current);
            current.clear();
        }
        return false;
    }
};
std::vector<std::vector<unsigned char>> CaptureImpl::messages;
std::vector<unsigned char> CaptureImpl::current;
int CaptureImpl::closeCount = 0;

struct ProtocolAccess : uWS::WebSocketProtocol<true, CaptureImpl> {
    static void callUnmaskInplace(char *data, char *stop, char *mask) {
        uWS::WebSocketProtocol<true, CaptureImpl>::unmaskInplace(data, stop, mask);
    }
};

static void fillPattern(std::vector<char> &buf, uint32_t seed) {
    uint32_t x = seed;
    for (size_t i = 0; i < buf.size(); i++) {
        x = x * 1664525u + 1013904223u;
        buf[i] = (char) ((x >> 24) ^ (x >> 16));
    }
}

static void testFormatMessageParity() {
    std::vector<size_t> lengths;
    for (size_t n = 0; n <= 68; n++) lengths.push_back(n);
    const size_t extra[] = {125, 126, 127, 128, 255, 256, 257, 4095, 4096, 4097, 65535, 65536, 65537, 262144};
    for (size_t n : extra) lengths.push_back(n);

    std::vector<char> src(262144 + 32);
    fillPattern(src, 0x12345678u);
    std::vector<char> dst(262144 + 64);

    srand(42);
    for (size_t len : lengths) {
        for (size_t align = 0; align < 4; align++) {
            memset(dst.data(), 0xCC, len + 48);
            size_t n = uWS::protocol::formatMessage<false>(
                dst.data() + align, src.data() + align, len, uWS::BINARY, len, false, true);
            size_t hdr = (len < 126) ? 6 : (len <= 65535 ? 8 : 14);
            assert(n == hdr + len);

            const char *mask = dst.data() + align + hdr - 4;
            for (size_t i = 0; i < len; i++) {
                char expected = (char) (src[align + i] ^ mask[i & 3]);
                if (dst[align + hdr + i] != expected) {
                    std::cerr << "formatMessage<false> mismatch len=" << len << " align=" << align << " i=" << i << std::endl;
                    std::abort();
                }
            }
            for (size_t g = 0; g < align; g++) {
                assert((unsigned char) dst[g] == 0xCC);
            }
            for (size_t g = 0; g < 16; g++) {
                assert((unsigned char) dst[align + n + g] == 0xCC);
            }

            /* Server path must copy payload unchanged without masking */
            memset(dst.data(), 0xDD, len + 48);
            size_t sn = uWS::protocol::formatMessage<true>(
                dst.data() + align, src.data() + align, len, uWS::BINARY, len, false, true);
            size_t shdr = (len < 126) ? 2 : (len <= 65535 ? 4 : 10);
            assert(sn == shdr + len);
            if (len > 0) {
                assert(memcmp(dst.data() + align + shdr, src.data() + align, len) == 0);
            }
            for (size_t g = 0; g < 16; g++) {
                assert((unsigned char) dst[align + sn + g] == 0xDD);
            }
        }
    }
}

static void testUnmaskInplaceParity() {
    std::vector<size_t> spans;
    for (size_t s = 0; s <= 70; s++) spans.push_back(s);
    const size_t extra[] = {127, 128, 129, 4095, 4096, 4097, 65536};
    for (size_t s : extra) spans.push_back(s);

    char masks[3][4] = {
        {(char) 0xA5, (char) 0x5A, (char) 0x3C, (char) 0xC3},
        {0x00, 0x00, 0x00, 0x00},
        {(char) 0xFF, 0x01, 0x7F, (char) 0x80}
    };

    for (auto &mask : masks) {
        for (size_t span : spans) {
            for (size_t align = 0; align < 4; align++) {
                std::vector<char> buf(span + 64);
                fillPattern(buf, (uint32_t) (0x9E3779B9u ^ (span * 31 + align)));
                std::vector<char> orig = buf;

                ProtocolAccess::callUnmaskInplace(buf.data() + align + 16, buf.data() + align + 16 + span, mask);

                size_t touched = (span == 0) ? 0 : (((span + 3) >> 2) << 2);
                for (size_t i = 0; i < buf.size(); i++) {
                    char want = orig[i];
                    if (i >= align + 16 && i < align + 16 + touched) {
                        want = (char) (orig[i] ^ mask[(i - (align + 16)) & 3]);
                    }
                    if (buf[i] != want) {
                        std::cerr << "unmaskInplace mismatch span=" << span << " align=" << align << " i=" << i << std::endl;
                        std::abort();
                    }
                }
            }
        }
    }

    /* data >= stop must return immediately without reading mask or modifying data */
    char guard[16];
    for (int i = 0; i < 16; i++) guard[i] = (char) (i + 1);
    char copy[16];
    memcpy(copy, guard, 16);
    ProtocolAccess::callUnmaskInplace(guard + 8, guard + 8, nullptr);
    ProtocolAccess::callUnmaskInplace(guard + 8, guard + 4, nullptr);
    assert(memcmp(guard, copy, 16) == 0);
}

static void testContinuationAndPipelining() {
    /* Two back-to-back masked client frames: first is 131077 bytes (non-mult-of-4),
     * second is 37 bytes immediately following it so any overwrite past remainingBytes fails. */
    const size_t len1 = 131077;
    const size_t len2 = 37;
    std::vector<char> p1(len1), p2(len2);
    fillPattern(p1, 0xCAFEBABEu);
    fillPattern(p2, 0xFEEDFACEu);

    std::vector<char> wire(len1 + len2 + 64);
    srand(99);
    size_t n1 = uWS::protocol::formatMessage<false>(wire.data(), p1.data(), len1, uWS::BINARY, len1, false, true);
    size_t n2 = uWS::protocol::formatMessage<false>(wire.data() + n1, p2.data(), len2, uWS::BINARY, len2, false, true);
    size_t totalWire = n1 + n2;

    const size_t chunkSizes[] = {1, 3, 7, 17, 64, 1000, 4096, 16384, 65536};
    for (size_t csz : chunkSizes) {
        CaptureImpl::messages.clear();
        CaptureImpl::current.clear();
        CaptureImpl::closeCount = 0;
        uWS::WebSocketState<true> st;
        std::vector<char> buf(csz + 128, 0);

        size_t pos = 0;
        while (pos < totalWire) {
            size_t take = (totalWire - pos < csz) ? (totalWire - pos) : csz;
            memcpy(buf.data() + 32, wire.data() + pos, take);
            uWS::WebSocketProtocol<true, CaptureImpl>::consume(buf.data() + 32, (unsigned int) take, &st, nullptr);
            pos += take;
        }

        assert(CaptureImpl::closeCount == 0);
        assert(CaptureImpl::messages.size() == 2);
        assert(CaptureImpl::messages[0].size() == len1);
        assert(CaptureImpl::messages[1].size() == len2);
        assert(memcmp(CaptureImpl::messages[0].data(), p1.data(), len1) == 0);
        assert(memcmp(CaptureImpl::messages[1].data(), p2.data(), len2) == 0);
    }
}

int main() {
    testFormatMessageParity();
    testUnmaskInplaceParity();
    testContinuationAndPipelining();
    std::cout << "ALL PASS" << std::endl;
    return 0;
}
