#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline int wifi_hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static inline void wifi_url_decode_in_place(char * s)
{
    if (!s) return;
    char * dst = s;
    for (const char * src = s; *src; ++src) {
        if (*src == '%' && src[1] && src[2]) {
            const int hi = wifi_hex_val(src[1]);
            const int lo = wifi_hex_val(src[2]);
            if (hi >= 0 && lo >= 0) {
                *dst++ = (char)((hi << 4) | lo);
                src += 2;
                continue;
            }
        }
        *dst++ = *src;
    }
    *dst = '\0';
}

static inline bool wifi_is_safe_sdcard_path(const char * p)
{
    if (!p || strncmp(p, "/sdcard/c64", 11) != 0) return false;
    if (p[11] != '\0' && p[11] != '/') return false;
    if (strstr(p, "//") != nullptr) return false;
    const size_t len = strlen(p);
    if (len >= 3 && strcmp(p + len - 3, "/..") == 0) return false;
    if (strstr(p, "/../") != nullptr || strstr(p, "/./") != nullptr) return false;
    if (len >= 2 && strcmp(p + len - 2, "/.") == 0) return false;
    return true;
}

static inline bool wifi_is_safe_filename_component(const char * name)
{
    if (!name || name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }
    for (const char * p = name; *p; ++p) {
        if (*p == '/' || *p == '\\') return false;
    }
    return true;
}

static inline size_t wifi_json_escape_str(const char * src, char * dst, size_t dstCap)
{
    if (!dst || dstCap == 0) return 0;
    if (!src) {
        dst[0] = '\0';
        return 0;
    }
    size_t out = 0;
    for (const uint8_t * p = reinterpret_cast<const uint8_t *>(src); *p; ++p) {
        const uint8_t c = *p;
        if (c == '"' || c == '\\') {
            if (out + 2 >= dstCap) break;
            dst[out++] = '\\';
            dst[out++] = (char)c;
        } else if (c < 0x20 || c == 0x7F) {
            if (out + 1 >= dstCap) break;
            dst[out++] = ' ';
        } else {
            if (out + 1 >= dstCap) break;
            dst[out++] = (char)c;
        }
    }
    dst[out] = '\0';
    return out;
}

#ifdef __cplusplus
}
#endif
