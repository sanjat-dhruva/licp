/**
 * @file licp_base64.c
 * @brief Base64 encoder.
 * @ingroup common
 */
#include "licp/common/licp_base64.h"

size_t licp_base64_encode(const uint8_t *in, size_t len, char *out, size_t cap)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (out == NULL || cap == 0u) {
        return 0;
    }
    if (cap < LICP_BASE64_LEN(len) || (in == NULL && len > 0u)) {
        out[0] = '\0';
        return 0;
    }
    size_t k = 0;
    for (size_t i = 0; i < len; i += 3u) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1u < len) {
            v |= (uint32_t)in[i + 1u] << 8;
        }
        if (i + 2u < len) {
            v |= in[i + 2u];
        }
        out[k++] = abc[(v >> 18) & 0x3Fu];
        out[k++] = abc[(v >> 12) & 0x3Fu];
        out[k++] = (i + 1u < len) ? abc[(v >> 6) & 0x3Fu] : '=';
        out[k++] = (i + 2u < len) ? abc[v & 0x3Fu] : '=';
    }
    out[k] = '\0';
    return k;
}
