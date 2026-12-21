/**
 * @file licp_base64.h
 * @brief Base64 encoding (RFC 4648, standard alphabet, with padding).
 *
 * Used to put binary fields (frame bytes, reception context) into JSON
 * messages for the network server.
 *
 * @ingroup common
 */
#ifndef LICP_COMMON_BASE64_H
#define LICP_COMMON_BASE64_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @addtogroup common
 *  @{ */

/** @brief Characters needed to encode @p n bytes, including the terminating NUL. */
#define LICP_BASE64_LEN(n) ((((n) + 2u) / 3u) * 4u + 1u)

/**
 * @brief Encode @p len bytes as NUL-terminated base64 text.
 * @param in  Bytes to encode (may be NULL when @p len is 0).
 * @param len Number of bytes.
 * @param out Output buffer.
 * @param cap Size of @p out; at least LICP_BASE64_LEN(@p len).
 * @return Characters written, excluding the NUL; 0 if @p out is too small
 *         (then @p out is an empty string when @p cap > 0).
 */
size_t licp_base64_encode(const uint8_t *in, size_t len, char *out, size_t cap);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* LICP_COMMON_BASE64_H */
