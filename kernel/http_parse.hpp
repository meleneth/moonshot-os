#pragma once

#include <stddef.h>
#include <stdint.h>

namespace http_parse {

struct Slice {
    const char* data;
    size_t size;
};

struct ParsedRequest {
    Slice method;
    Slice scheme;
    Slice host;
    Slice path;
    Slice query;
    bool valid;
};

struct QueryParam {
    Slice value;
    bool found;
};

bool is_printable_ascii(char c);
bool slice_eq(Slice slice, const char* text);
bool parse_request_line(const char* line, size_t size, ParsedRequest* out);
QueryParam find_query_param(Slice query, const char* name);

} // namespace http_parse
