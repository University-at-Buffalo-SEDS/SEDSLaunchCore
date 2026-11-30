#include "launchcore/hmac_sha256.h"
#include "launchcore/image.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void unhex(const char *hex, uint8_t *out, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        unsigned value = 0u;
        assert(sscanf(&hex[i * 2u], "%2x", &value) == 1);
        out[i] = (uint8_t)value;
    }
}

typedef struct {
    uint8_t key_byte;   /* key = key_len copies of key_byte, unless key_seq */
    size_t key_len;
    int key_seq;        /* key = 0x01, 0x02, ... */
    const char *data;   /* text, or NULL for data_len copies of data_byte */
    uint8_t data_byte;
    size_t data_len;
    const char *mac;    /* hex; shorter than 64 digits = truncated output */
} rfc4231_case_t;

/* RFC 4231 section 4, HMAC-SHA-256 test cases 1-7. */
static const rfc4231_case_t rfc4231[] = {
    {0x0b, 20, 0, "Hi There", 0, 0, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"},
    {0, 0, 0, "what do ya want for nothing?", 0, 0, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"},
    {0xaa, 20, 0, NULL, 0xdd, 50, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"},
    {0, 25, 1, NULL, 0xcd, 50, "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"},
    {0x0c, 20, 0, "Test With Truncation", 0, 0, "a3b6167473100ee06e0c796c2955552b"},
    {0xaa, 131, 0, "Test Using Larger Than Block-Size Key - Hash Key First", 0, 0,
     "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"},
    {0xaa, 131, 0,
     "This is a test using a larger than block-size key and a larger than block-size data. "
     "The key needs to be hashed before being used by the HMAC algorithm.", 0, 0,
     "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"},
};

static void test_rfc4231(void)
{
    for (size_t c = 0; c < sizeof(rfc4231) / sizeof(rfc4231[0]); ++c) {
        const rfc4231_case_t *tc = &rfc4231[c];
        uint8_t key[131];
        uint8_t data[64];
        const uint8_t *key_ptr = key;
        size_t key_len = tc->key_len;
        if (c == 1u) {
            key_ptr = (const uint8_t *)"Jefe";
            key_len = 4u;
        } else {
            for (size_t i = 0; i < key_len; ++i) key[i] = tc->key_seq ? (uint8_t)(i + 1u) : tc->key_byte;
        }
        const void *msg = tc->data;
        size_t msg_len = tc->data ? strlen(tc->data) : tc->data_len;
        if (tc->data == NULL) {
            memset(data, tc->data_byte, tc->data_len);
            msg = data;
        }
        uint8_t expected[32];
        size_t mac_len = strlen(tc->mac) / 2u;
        unhex(tc->mac, expected, mac_len);
        uint8_t out[32];
        launchcore_hmac_sha256(key_ptr, key_len, msg, msg_len, out);
        assert(memcmp(out, expected, mac_len) == 0);
    }
}

static void test_ct_equal(void)
{
    uint8_t a[40], b[40];
    for (size_t i = 0; i < sizeof(a); ++i) a[i] = b[i] = (uint8_t)(i * 7u);
    assert(launchcore_ct_equal(a, b, sizeof(a)));
    assert(launchcore_ct_equal(a, b, 0u));
    for (size_t i = 0; i < sizeof(a); ++i) {
        for (unsigned bit = 0; bit < 8u; ++bit) {
            b[i] ^= (uint8_t)(1u << bit);
            assert(!launchcore_ct_equal(a, b, sizeof(a)));
            assert(launchcore_ct_equal(a, b, i)); /* the prefix before the difference */
            b[i] ^= (uint8_t)(1u << bit);
        }
    }
}

/* TEST ONLY key material, generated at run time. */
static void make_test_key(uint8_t *key, size_t len, uint32_t seed)
{
    for (size_t i = 0; i < len; ++i) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        key[i] = (uint8_t)seed;
    }
}

static void test_verify(void)
{
    uint8_t key[32];
    make_test_key(key, sizeof(key), 0x1234567u);
    uint8_t hash[32];
    launchcore_sha256("bootloader image", 16u, hash);
    uint8_t sig[64];
    launchcore_hmac_sha256(key, sizeof(key), hash, sizeof(hash), sig);
    memset(&sig[32], 0, 32u);

    assert(launchcore_verify_bootloader_signature_hmac(hash, sig, 32u, key, sizeof(key)));
    /* Wrong lengths: truncated, padded to the bundle maximum, empty. */
    assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, 31u, key, sizeof(key)));
    assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, 16u, key, sizeof(key)));
    assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, 64u, key, sizeof(key)));
    assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, 0u, key, sizeof(key)));
    /* NULLs. */
    assert(!launchcore_verify_bootloader_signature_hmac(NULL, sig, 32u, key, sizeof(key)));
    assert(!launchcore_verify_bootloader_signature_hmac(hash, NULL, 32u, key, sizeof(key)));
    assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, 32u, NULL, sizeof(key)));
    /* Any flipped bit in the signature, hash, or key. */
    for (size_t i = 0; i < 32u; ++i) {
        sig[i] ^= 0x80u;
        assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, 32u, key, sizeof(key)));
        sig[i] ^= 0x80u;
        hash[i] ^= 0x01u;
        assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, 32u, key, sizeof(key)));
        hash[i] ^= 0x01u;
        key[i] ^= 0x10u;
        assert(!launchcore_verify_bootloader_signature_hmac(hash, sig, 32u, key, sizeof(key)));
        key[i] ^= 0x10u;
    }
    assert(launchcore_verify_bootloader_signature_hmac(hash, sig, 32u, key, sizeof(key)));

    /* Short and unprovisioned keys are refused even with a matching MAC. */
    uint8_t short_sig[32];
    launchcore_hmac_sha256(key, 15u, hash, sizeof(hash), short_sig);
    assert(!launchcore_verify_bootloader_signature_hmac(hash, short_sig, 32u, key, 15u));
    launchcore_hmac_sha256(key, 16u, hash, sizeof(hash), short_sig);
    assert(launchcore_verify_bootloader_signature_hmac(hash, short_sig, 32u, key, 16u));
    uint8_t blank[32];
    for (int fill = 0; fill < 2; ++fill) {
        memset(blank, fill ? 0xFF : 0x00, sizeof(blank));
        uint8_t blank_sig[32];
        launchcore_hmac_sha256(blank, sizeof(blank), hash, sizeof(hash), blank_sig);
        assert(!launchcore_verify_bootloader_signature_hmac(hash, blank_sig, 32u, blank, sizeof(blank)));
    }
    /* An all-zero signature never verifies. */
    uint8_t zero[32] = {0};
    assert(!launchcore_verify_bootloader_signature_hmac(hash, zero, 32u, key, sizeof(key)));
}

int main(void)
{
    test_rfc4231();
    test_ct_equal();
    test_verify();
    puts("hmac_sha256 ok");
    return 0;
}
