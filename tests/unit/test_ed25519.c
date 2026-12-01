/* Ed25519 verification (ed25519_verify.c + Monocypher) against RFC 8032
 * section 7.1 test vectors, key selection by id, and malformed signatures. */
#include "launchcore/signing.h"
#include "monocypher-ed25519.h"
#include <assert.h>
#include <stdbool.h>
#ifdef LAUNCHCORE_TEST_COMPACT_BACKEND
#define LAUNCHCORE_TEST_BACKEND_NAME "compact"
#else
#define LAUNCHCORE_TEST_BACKEND_NAME "monocypher"
#endif
#include <stdio.h>
#include <string.h>

static void hex(const char *text, uint8_t *out, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        unsigned int byte;
        assert(sscanf(&text[2u * i], "%2x", &byte) == 1);
        out[i] = (uint8_t)byte;
    }
}

static launchcore_public_key_t table[3];
static size_t table_count;

const launchcore_public_key_t *launchcore_signing_public_keys(size_t *count)
{
    *count = table_count;
    return table;
}

/* RFC 8032 7.1 TEST 1 and TEST 2 (test vectors; the private keys are public). */
#define T1_PK "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
#define T1_SIG "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"
#define T2_PK "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"
#define T2_SIG "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"

int main(void)
{
    uint8_t sig1[64], sig2[64];
    uint8_t msg2[1] = {0x72};
    hex(T1_SIG, sig1, 64);
    hex(T2_SIG, sig2, 64);
    hex(T1_PK, table[0].key, 32);
    hex(T2_PK, table[1].key, 32);

    /* No keys: nothing verifies. */
    table_count = 0;
    assert(!launchcore_ed25519_verify(0u, sig1, NULL, 0u));
    assert(launchcore_signing_key_ids(NULL, 0u) == 0u);

    table_count = 2;
    uint32_t id1 = launchcore_public_key_id(table[0].key);
    uint32_t id2 = launchcore_public_key_id(table[1].key);
    assert(id1 != 0u && id2 != 0u && id1 != id2);
    /* First four bytes of SHA-256(T1_PK), little endian (tools compute the same). */
    uint8_t digest[32];
    assert(launchcore_sha256(table[0].key, 32u, digest));
    assert(id1 == ((uint32_t)digest[0] | ((uint32_t)digest[1] << 8) | ((uint32_t)digest[2] << 16) |
        ((uint32_t)digest[3] << 24)));
    uint32_t ids[4] = {0};
    assert(launchcore_signing_key_ids(ids, 4u) == 2u && ids[0] == id1 && ids[1] == id2);

    /* RFC vectors, by id and with any key. */
    assert(launchcore_ed25519_verify(id1, sig1, NULL, 0u));
    assert(launchcore_ed25519_verify(0u, sig1, NULL, 0u));
    assert(launchcore_ed25519_verify(id2, sig2, msg2, 1u));
    assert(launchcore_ed25519_verify(0u, sig2, msg2, 1u));
    /* Wrong key id, unknown key id. */
    assert(!launchcore_ed25519_verify(id2, sig1, NULL, 0u));
    assert(!launchcore_ed25519_verify(id1 ^ 1u, sig1, NULL, 0u));
    /* Wrong message, flipped signature bits. */
    uint8_t other = 0x73;
    assert(!launchcore_ed25519_verify(0u, sig2, &other, 1u));
    for (size_t i = 0; i < 64u; i += 7u) {
        uint8_t bad[64];
        memcpy(bad, sig2, 64);
        bad[i] ^= 0x01u;
        assert(!launchcore_ed25519_verify(0u, bad, msg2, 1u));
    }
    /* Non-canonical S (S + L) is refused (no malleability). */
    static const uint8_t L[32] = {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2,
        0xde, 0xf9, 0xde, 0x14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};
    uint8_t malleable[64];
    memcpy(malleable, sig2, 64);
    unsigned int carry = 0u;
    for (size_t i = 0; i < 32u; ++i) {
        unsigned int sum = (unsigned int)malleable[32u + i] + L[i] + carry;
        malleable[32u + i] = (uint8_t)sum;
        carry = sum >> 8;
    }
    assert(!launchcore_ed25519_verify(0u, malleable, msg2, 1u));
    /* Blank (erased) keys in the table are skipped, never matched. */
    memset(table[2].key, 0xFF, 32);
    table_count = 3;
    assert(launchcore_ed25519_verify(0u, sig2, msg2, 1u));
    memset(table[0].key, 0x00, 32);
    assert(!launchcore_ed25519_verify(0u, sig1, NULL, 0u));
    /* NULL arguments. */
    assert(!launchcore_ed25519_verify(0u, NULL, msg2, 1u));
    assert(!launchcore_ed25519_verify(0u, sig2, NULL, 1u));

    /* Monocypher's signer (used by the other tests) agrees with the RFC. */
    uint8_t seed[32], sk[64], pk[32], sig[64];
    hex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60", seed, 32);
    crypto_ed25519_key_pair(sk, pk, seed);
    crypto_ed25519_sign(sig, sk, NULL, 0u);
    assert(memcmp(sig, sig1, 64) == 0);
    /* The backend agrees with Monocypher's verifier on generated signatures
     * (lengths across SHA-512 block boundaries) and on corrupted ones. */
    static uint8_t msg[300];
    for (unsigned int round = 0; round < 64u; ++round) {
        uint8_t kp_seed[32], k_sk[64], k_pk[32], k_sig[64];
        for (size_t i = 0; i < 32u; ++i) kp_seed[i] = (uint8_t)(round * 37u + i * 11u + 1u);
        crypto_ed25519_key_pair(k_sk, k_pk, kp_seed);
        size_t len = (round * 7u) % sizeof(msg);
        for (size_t i = 0; i < len; ++i) msg[i] = (uint8_t)(i * round + 3u);
        crypto_ed25519_sign(k_sig, k_sk, msg, len);
        assert(launchcore_ed25519_check_one(k_sig, k_pk, msg, len));
        uint8_t bad[64];
        memcpy(bad, k_sig, 64);
        bad[round % 64u] ^= (uint8_t)(1u << (round % 8u));
        bool expected = crypto_ed25519_check(bad, k_pk, msg, len) == 0;
        assert(launchcore_ed25519_check_one(bad, k_pk, msg, len) == expected);
        if (len > 0u) {
            msg[len / 2u] ^= 0x10u;
            assert(!launchcore_ed25519_check_one(k_sig, k_pk, msg, len));
        }
        uint8_t other_pk[32];
        memcpy(other_pk, k_pk, 32);
        other_pk[5] ^= 0x01u;
        assert(launchcore_ed25519_check_one(k_sig, other_pk, msg, len) ==
            (crypto_ed25519_check(k_sig, other_pk, msg, len) == 0));
    }
    printf("ed25519 (%s backend): ok\n", LAUNCHCORE_TEST_BACKEND_NAME);
    return 0;
}
