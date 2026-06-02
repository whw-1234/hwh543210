#include "crypto_utils.h"

#include "mbedtls/base64.h"
#include "mbedtls/md.h"

#include "esp_log.h"

#define TAG "CRYPTO"

size_t app_base64_encoded_size(size_t input_len)
{
    /* mbedtls 公式：(n + 2) / 3 * 4 + 1（含 NUL） */
    return ((input_len + 2) / 3) * 4 + 1;
}

int app_base64_encode(const uint8_t *in, size_t in_len,
                      char *out, size_t *out_len)
{
    if (!in || !out || !out_len) {
        return -1;
    }

    int ret = mbedtls_base64_encode((unsigned char *)out,
                                    *out_len,
                                    out_len,
                                    in,
                                    in_len);
    if (ret != 0) {
        ESP_LOGE(TAG, "base64 encode failed: -0x%04x", -ret);
    }

    return ret;
}

int app_base64_decode(const char *in, size_t in_len,
                      uint8_t *out, size_t *out_len)
{
    if (!in || !out_len) {
        return -1;
    }

    int ret = mbedtls_base64_decode(out,
                                    out ? *out_len : 0,
                                    out_len,
                                    (const unsigned char *)in,
                                    in_len);

    /*
     * MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL 也算"成功"——
     * 调用方可以只传 out=NULL 来获取所需大小。
     */
    if (ret != 0 && ret != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL) {
        ESP_LOGE(TAG, "base64 decode failed: -0x%04x", -ret);
    }

    return ret;
}

int app_hmac(int md_type,
             const uint8_t *key, size_t key_len,
             const uint8_t *data, size_t data_len,
             uint8_t *output, size_t output_size)
{
    if (!key || !data || !output) {
        return -1;
    }

    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(md_type);
    if (md_info == NULL) {
        ESP_LOGE(TAG, "unsupported md_type: %d", md_type);
        return -1;
    }

    size_t md_size = mbedtls_md_get_size(md_info);
    if (output_size < md_size) {
        ESP_LOGE(TAG, "output buffer too small: need %zu, got %zu", md_size, output_size);
        return -1;
    }

    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);

    int ret = mbedtls_md_setup(&ctx, md_info, 1); /* 1 = HMAC mode */
    if (ret != 0) {
        ESP_LOGE(TAG, "md_setup failed: -0x%04x", -ret);
        mbedtls_md_free(&ctx);
        return ret;
    }

    ret = mbedtls_md_hmac_starts(&ctx, key, key_len);
    if (ret == 0) {
        ret = mbedtls_md_hmac_update(&ctx, data, data_len);
    }
    if (ret == 0) {
        ret = mbedtls_md_hmac_finish(&ctx, output);
    }

    if (ret != 0) {
        ESP_LOGE(TAG, "hmac failed: -0x%04x", -ret);
    }

    mbedtls_md_free(&ctx);
    return ret;
}

int app_hmac_sha256(const uint8_t *key, size_t key_len,
                    const uint8_t *data, size_t data_len,
                    uint8_t *output, size_t output_size)
{
    return app_hmac(MBEDTLS_MD_SHA256,
                    key, key_len,
                    data, data_len,
                    output, output_size);
}
