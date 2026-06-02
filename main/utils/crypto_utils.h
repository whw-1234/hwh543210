#ifndef CRYPTO_UTILS_H
#define CRYPTO_UTILS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================
 * Base64 编解码
 *
 * 对 mbedtls_base64_encode / mbedtls_base64_decode 的统一封装。
 * 项目内所有 Base64 需求统一走这里，不要直接调用 mbedtls。
 * ========================================================= */

/*
 * 计算 Base64 编码后的输出长度（含 padding，不含 NUL）。
 */
size_t app_base64_encoded_size(size_t input_len);

/*
 * Base64 编码。
 *
 * 参数：
 *   in      — 输入数据
 *   in_len  — 输入长度
 *   out     — 输出缓冲区
 *   out_len — [in] 缓冲区大小  [out] 实际写入长度
 *
 * 返回 0 成功，非 0 失败。
 */
int app_base64_encode(const uint8_t *in, size_t in_len,
                      char *out, size_t *out_len);

/*
 * Base64 解码。
 *
 * 参数：
 *   in      — Base64 字符串
 *   in_len  — 字符串长度
 *   out     — 输出缓冲区（可传 NULL，此时 out_len 返回所需大小）
 *   out_len — [in] 缓冲区大小  [out] 实际写入长度
 *
 * 返回 0 成功，非 0 失败。
 */
int app_base64_decode(const char *in, size_t in_len,
                      uint8_t *out, size_t *out_len);

/* =========================================================
 * HMAC 签名
 *
 * 对 mbedtls_md_hmac_* 的统一封装。
 * ========================================================= */

/*
 * HMAC-SHA256 签名。
 *
 * 参数：
 *   key        — 密钥
 *   key_len    — 密钥长度
 *   data       — 待签名数据
 *   data_len   — 数据长度
 *   output     — 输出缓冲区（至少 32 字节）
 *   output_size — 输出缓冲区大小
 *
 * 返回 0 成功，非 0 失败。
 */
int app_hmac_sha256(const uint8_t *key, size_t key_len,
                    const uint8_t *data, size_t data_len,
                    uint8_t *output, size_t output_size);

/*
 * 通用 HMAC 签名（支持 MD5/SHA1/SHA256）。
 *
 * 参数：
 *   md_type    — mbedtls 算法类型（如 MBEDTLS_MD_SHA256）
 *   key        — 密钥
 *   key_len    — 密钥长度
 *   data       — 待签名数据
 *   data_len   — 数据长度
 *   output     — 输出缓冲区
 *   output_size — 输出缓冲区大小
 *
 * 返回 0 成功，非 0 失败。
 */
int app_hmac(int md_type,
             const uint8_t *key, size_t key_len,
             const uint8_t *data, size_t data_len,
             uint8_t *output, size_t output_size);

#ifdef __cplusplus
}
#endif

#endif
