#include <iostream>
#include <cassert>
#include <string>

#include "../src/Multipart.h"

/* Returns the data of the first part, or "<invalid>" if the content type was not accepted */
static std::string firstPart(std::string_view contentType, std::string body) {
    uWS::MultipartParser mp(contentType);
    if (!mp.isValid()) {
        return "<invalid>";
    }
    mp.setBody(body);
    std::pair<std::string_view, std::string_view> headers[10];
    std::optional<std::string_view> part = mp.getNextPart(headers);
    return part.has_value() ? std::string(part.value()) : "<no part>";
}

int main() {
    std::string body = "--abc\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\nhello\r\n--abc--\r\n";

    /* Plain boundary */
    assert(firstPart("multipart/form-data; boundary=abc", body) == "hello");
    assert(firstPart("multipart/form-data;boundary=abc", body) == "hello");

    /* Quoted boundary, as sent by PowerShell (#1248), also with a quoted-pair */
    assert(firstPart("multipart/form-data; boundary=\"abc\"", body) == "hello");
    assert(firstPart("multipart/form-data; boundary=\"a\\bc\"", body) == "hello");

    /* Other parameters before or after the boundary */
    assert(firstPart("multipart/form-data; charset=utf-8; boundary=abc", body) == "hello");
    assert(firstPart("multipart/form-data; boundary=abc; charset=utf-8", body) == "hello");
    assert(firstPart("multipart/form-data; boundary=\"abc\"; charset=utf-8", body) == "hello");

    /* Parameter names are case-insensitive, whitespace around = and ; is allowed */
    assert(firstPart("multipart/form-data; Boundary=abc", body) == "hello");
    assert(firstPart("multipart/form-data ; boundary = abc ;", body) == "hello");

    /* A boundary may contain = (RFC 2046 bchars) */
    std::string equalBody = "--a=b\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\nhello\r\n--a=b--\r\n";
    assert(firstPart("multipart/form-data; boundary=a=b", equalBody) == "hello");
    assert(firstPart("multipart/form-data; boundary=\"a=b\"", equalBody) == "hello");

    /* No boundary parameter, empty, unterminated or too long boundary */
    assert(firstPart("multipart/form-data", body) == "<invalid>");
    assert(firstPart("multipart/form-data; charset=utf-8", body) == "<invalid>");
    assert(firstPart("multipart/form-data; boundary=", body) == "<invalid>");
    assert(firstPart("multipart/form-data; boundary=\"\"", body) == "<invalid>");
    assert(firstPart("multipart/form-data; boundary=\"abc", body) == "<invalid>");
    assert(firstPart("multipart/form-data; boundary=" + std::string(71, 'x'), body) == "<invalid>");
    assert(firstPart("text/plain; boundary=abc", body) == "<invalid>");

    /* 70 chars is the longest allowed boundary */
    std::string longBoundary(70, 'x');
    std::string longBody = "--" + longBoundary + "\r\n\r\nhello\r\n--" + longBoundary + "--\r\n";
    assert(firstPart("multipart/form-data; boundary=" + longBoundary, longBody) == "hello");
    assert(firstPart("multipart/form-data; boundary=\"" + longBoundary + "\"", longBody) == "hello");

    std::cout << "Multipart OK" << std::endl;
    return 0;
}
