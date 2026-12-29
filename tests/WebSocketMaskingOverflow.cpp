#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif

#include "../src/WebSocketProtocol.h"

/* Regression test for signed 32-bit int overflow in protocol::formatMessage<false>:
 * payloads exceeding INT_MAX (2 GiB - 1) overflowed `int i`, indexing mask[-3..-1]. */

static void testSmallBoundaries() {
    const size_t lengths[] = {0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 125, 126, 127, 4096, 65535, 65536};
    std::vector<char> src(65536);
    for (size_t i = 0; i < src.size(); i++) {
        src[i] = (char) ((i * 73 + 19) & 0xff);
    }

    srand(1234);
    for (size_t len : lengths) {
        std::vector<char> dst(len + 32, (char) 0xCC);
        size_t written = uWS::protocol::formatMessage<false>(
            dst.data(), src.data(), len, uWS::BINARY, len, false, true);
        size_t hdr = (len < 126) ? 6 : (len <= 65535 ? 8 : 14);
        assert(written == hdr + len);

        /* Verify exact payload masking against RFC 6455 section 5.3 */
        const char *mask = dst.data() + hdr - 4;
        for (size_t i = 0; i < len; i++) {
            char expected = (char) (src[i] ^ mask[i & 3]);
            if (dst[hdr + i] != expected) {
                std::cerr << "Mismatch at len=" << len << " i=" << i << std::endl;
                std::abort();
            }
        }

        /* Verify no writes past end of formatted frame */
        for (size_t g = 0; g < 16; g++) {
            assert((unsigned char) dst[written + g] == 0xCC);
        }
    }
}

static void testOverTwoGiB() {
#if (defined(__unix__) || defined(__APPLE__)) && (SIZE_MAX > INT_MAX)
    const size_t payloadLen = ((size_t) INT_MAX) + 17; /* 2 GiB + 16 bytes */
    const size_t frameCap = payloadLen + 32;

    /* Read-only anonymous zero mapping uses kernel zero pages (minimal RSS) */
    char *src = (char *) mmap(nullptr, payloadLen, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    char *dst = (char *) mmap(nullptr, frameCap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (src == MAP_FAILED || dst == MAP_FAILED) {
        if (src != MAP_FAILED) munmap(src, payloadLen);
        if (dst != MAP_FAILED) munmap(dst, frameCap);
        std::cerr << "mmap failed for 2 GiB overflow regression test" << std::endl;
        std::abort();
    }

    /* Sentinel bytes immediately after the 14-byte header + payload */
    memset(dst + 14 + payloadLen, 0xCC, 16);

    srand(12345);
    size_t written = uWS::protocol::formatMessage<false>(
        dst, src, payloadLen, uWS::BINARY, payloadLen, false, true);
    assert(written == 14 + payloadLen);

    /* src is all zeros, so dst[14 + k] must equal mask[k & 3] across the INT_MAX boundary */
    const char *mask = dst + 10;
    const size_t checkStart = ((size_t) INT_MAX) - 7;
    for (size_t k = checkStart; k < payloadLen; k++) {
        if (dst[14 + k] != mask[k & 3]) {
            std::cerr << "Overflow mismatch at k=" << k
                      << " got=" << (unsigned int) (unsigned char) dst[14 + k]
                      << " want=" << (unsigned int) (unsigned char) mask[k & 3] << std::endl;
            munmap(dst, frameCap);
            munmap(src, payloadLen);
            std::abort();
        }
    }

    for (size_t g = 0; g < 16; g++) {
        assert((unsigned char) dst[written + g] == 0xCC);
    }

    munmap(dst, frameCap);
    munmap(src, payloadLen);
#endif
}

int main() {
    testSmallBoundaries();
    testOverTwoGiB();
    std::cout << "ALL PASS" << std::endl;
    return 0;
}
