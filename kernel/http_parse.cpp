#include "http_parse.hpp"

namespace {

size_t cstr_len(const char* s) {
    size_t n = 0;
    while (s[n] != '\0') ++n;
    return n;
}

const char* find_char(const char* begin, const char* end, char needle) {
    for (const char* p = begin; p < end; ++p) {
        if (*p == needle) return p;
    }
    return end;
}

bool starts_with(const char* begin, const char* end, const char* prefix) {
    for (size_t i = 0; prefix[i] != '\0'; ++i) {
        if (begin + i >= end || begin[i] != prefix[i]) return false;
    }
    return true;
}

} // namespace

namespace http_parse {

bool is_printable_ascii(char c) {
    return c >= 0x20 && c <= 0x7e;
}

bool slice_eq(Slice slice, const char* text) {
    const size_t len = cstr_len(text);
    if (slice.size != len) return false;
    for (size_t i = 0; i < len; ++i) {
        if (slice.data[i] != text[i]) return false;
    }
    return true;
}

bool parse_request_line(const char* line, size_t size, ParsedRequest* out) {
    if (line == nullptr || out == nullptr) return false;

    ParsedRequest parsed{};
    const char* begin = line;
    const char* end = line + size;
    const char* method_end = find_char(begin, end, ' ');
    if (method_end == end) return false;

    parsed.method = Slice{begin, static_cast<size_t>(method_end - begin)};
    if (!slice_eq(parsed.method, "GET")) return false;

    const char* target = method_end + 1;
    if (!starts_with(target, end, "http://")) return false;

    parsed.scheme = Slice{target, 4};
    const char* host_begin = target + 7;
    const char* path_begin = find_char(host_begin, end, '/');
    if (path_begin == end || path_begin == host_begin) return false;

    parsed.host = Slice{host_begin, static_cast<size_t>(path_begin - host_begin)};

    const char* query_begin = find_char(path_begin, end, '?');
    if (query_begin == end) {
        parsed.path = Slice{path_begin, static_cast<size_t>(end - path_begin)};
        parsed.query = Slice{end, 0};
    } else {
        parsed.path = Slice{path_begin, static_cast<size_t>(query_begin - path_begin)};
        parsed.query = Slice{query_begin + 1, static_cast<size_t>(end - query_begin - 1)};
    }

    if (parsed.path.size == 0) return false;
    parsed.valid = true;
    *out = parsed;
    return true;
}

QueryParam find_query_param(Slice query, const char* name) {
    if (name == nullptr) return QueryParam{};
    if (query.data == nullptr) return QueryParam{};
    const size_t name_size = cstr_len(name);
    const char* cursor = query.data;
    const char* end = query.data + query.size;

    while (cursor < end) {
        const char* part_end = cursor;
        while (part_end < end && *part_end != '&' && *part_end != ';') {
            ++part_end;
        }

        const char* eq = find_char(cursor, part_end, '=');
        if (eq != part_end && static_cast<size_t>(eq - cursor) == name_size) {
            bool name_matches = true;
            for (size_t i = 0; i < name_size; ++i) {
                if (cursor[i] != name[i]) {
                    name_matches = false;
                    break;
                }
            }
            if (name_matches) {
                return QueryParam{
                    .value = Slice{eq + 1, static_cast<size_t>(part_end - eq - 1)},
                    .found = true,
                };
            }
        }

        cursor = part_end;
        if (cursor < end) ++cursor;
    }

    return QueryParam{};
}

} // namespace http_parse
