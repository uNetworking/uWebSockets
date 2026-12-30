#include <iostream>
#include <string>
#include <vector>
#include <utility>

#include "../src/Multipart.h"

/* Parses one body and reports the parts, each with the headers the app can see.
 * The caller stops at the first zero length key, the way MultipartParser documents it. */
static std::vector<std::vector<std::pair<std::string, std::string>>> parseParts(std::string body) {
    std::vector<std::vector<std::pair<std::string, std::string>>> parts;

    uWS::MultipartParser mp("multipart/form-data;boundary=X");
    if (!mp.isValid()) {
        return parts;
    }

    /* The parser post pads inside the body, so hand it writable memory */
    unsigned int length = (unsigned int) body.length();
    body.append(32, 'E');
    mp.setBody(std::string_view(body.data(), length));

    std::pair<std::string_view, std::string_view> headers[10];
    while (true) {
        std::optional<std::string_view> part = mp.getNextPart(headers);
        if (!part.has_value()) {
            break;
        }

        std::vector<std::pair<std::string, std::string>> partHeaders;
        for (int i = 0; headers[i].first.length(); i++) {
            partHeaders.emplace_back(std::string(headers[i].first), std::string(headers[i].second));
        }
        parts.push_back(partHeaders);
    }

    return parts;
}

int main() {
    /* A part header field line carries the filename and the field name, so a parser that
     * keeps a control character in it, or that drops the rest of the fields over a malformed
     * one, hands the app something other than what a strict reader of the same body sees. */
    struct {
        const char *description;
        const char *body;
        size_t bodyLength;
        bool accept;
    } cases[] = {
        {"well formed part",
         "--X\r\ncontent-disposition: form-data; name=\"f\"; filename=\"a.txt\"\r\n\r\nBODY\r\n--X--\r\n", 0, true},
        {"part without any field line",
         "--X\r\n\r\nBODY\r\n--X--\r\n", 0, true},
        {"HTAB pads and stays inside the field value",
         "--X\r\ncontent-type:\ttext/plain;\tcharset=utf-8\r\n\r\nBODY\r\n--X--\r\n", 0, true},
        {"bare LF inside a field value",
         "--X\r\ncontent-disposition: form-data; name=\"f\"\nx-injected: 1\r\n\r\nBODY\r\n--X--\r\n", 0, false},
        {"NUL inside a field value",
         "--X\r\ncontent-type: text/plain\0evil\r\n\r\nBODY\r\n--X--\r\n", 51, false},
        {"bare LF where the colon belongs",
         "--X\r\ncontent-type\ncontent-disposition: form-data; name=\"f\"\r\n\r\nBODY\r\n--X--\r\n", 0, false},
        {"empty field name",
         "--X\r\n: x\r\ncontent-disposition: form-data; name=\"f\"; filename=\"e.exe\"\r\n\r\nBODY\r\n--X--\r\n", 0, false},
        {"space between the field name and the colon",
         "--X\r\ncontent-type : text/plain\r\n\r\nBODY\r\n--X--\r\n", 0, false},
    };

    for (auto &c : cases) {
        std::string body = c.bodyLength ? std::string(c.body, c.bodyLength) : std::string(c.body);
        auto parts = parseParts(body);

        if (parts.size() != (c.accept ? 1u : 0u)) {
            std::cerr << "Multipart \"" << c.description << "\" expected " << (c.accept ? "one part" : "no part")
                      << ", got " << parts.size() << std::endl;
            return 1;
        }
    }

    /* Valid field lines keep their key and value */
    auto parts = parseParts("--X\r\ncontent-disposition: form-data; name=\"f\"\r\ncontent-type:\ttext/plain\r\n\r\nBODY\r\n--X--\r\n");
    if (parts.size() != 1 || parts[0].size() != 2
        || parts[0][0].first != "content-disposition" || parts[0][0].second != "form-data; name=\"f\""
        || parts[0][1].first != "content-type" || parts[0][1].second != "text/plain") {
        std::cerr << "Multipart field lines were not parsed as expected" << std::endl;
        return 1;
    }

    std::cout << "MULTIPART DONE" << std::endl;
}
