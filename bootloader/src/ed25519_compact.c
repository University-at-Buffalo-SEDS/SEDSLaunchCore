/*
 * Compact Ed25519 verification backend (LAUNCHCORE_ED25519_BACKEND=compact),
 * built on TweetNaCl's public-domain group arithmetic and SHA-512
 * (third_party/tweetnacl, unmodified and included here). For bootloaders with
 * little flash: about a third of the Monocypher backend's size, much slower
 * (boot time, not flash, pays). Verification of public data only.
 *
 * RFC 8032 cofactorless verification: decode A (refusing invalid points),
 * require S < L, k = SHA-512(R || A || M) mod L, accept when
 * encode(S*B - k*A) == R.
 */
#include "launchcore/signing.h"
#include <stdint.h>
#include <string.h>

#if !LAUNCHCORE_SIGNING
#error "ed25519_compact.c is for LAUNCHCORE_SIGNING=1 builds"
#endif

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wmissing-prototypes"
#pragma GCC diagnostic ignored "-Wmissing-braces"
#pragma GCC diagnostic ignored "-Wparentheses"
#if !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmissing-declarations"
#if __GNUC__ >= 15
#pragma GCC diagnostic ignored "-Wunterminated-string-initialization"
#endif
#endif
#endif
#include "tweetnacl.c"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/* Only key generation in tweetnacl.c calls this; it is never linked into a
 * bootloader (--gc-sections). Weak so a board's own definition wins. */
__attribute__((weak)) void randombytes(u8 *x, u64 n)
{
    (void)x;
    (void)n;
    for (;;) {
    }
}

typedef struct {
    u8 state[64];
    u8 block[128];
    size_t used;
    u64 total;
} sha512_stream_t;

static void sha512_init(sha512_stream_t *s)
{
    memcpy(s->state, iv, sizeof(s->state));
    s->used = 0u;
    s->total = 0u;
}

static void sha512_update(sha512_stream_t *s, const u8 *data, size_t len)
{
    s->total += len;
    while (len > 0u) {
        size_t n = sizeof(s->block) - s->used;
        if (n > len) n = len;
        memcpy(&s->block[s->used], data, n);
        s->used += n;
        data += n;
        len -= n;
        if (s->used == sizeof(s->block)) {
            crypto_hashblocks(s->state, s->block, sizeof(s->block));
            s->used = 0u;
        }
    }
}

/* The same padding as TweetNaCl's crypto_hash(). */
static void sha512_final(sha512_stream_t *s, u8 out[64])
{
    u8 x[256];
    memset(x, 0, sizeof(x));
    memcpy(x, s->block, s->used);
    x[s->used] = 128u;
    size_t n = s->used < 112u ? 128u : 256u;
    x[n - 9] = (u8)(s->total >> 61);
    ts64(x + n - 8, s->total << 3);
    crypto_hashblocks(s->state, x, n);
    memcpy(out, s->state, 64);
}

/* S < L, little endian (no malleable signatures). */
static bool scalar_is_canonical(const u8 s[32])
{
    for (int i = 31; i >= 0; --i) {
        if (s[i] < (u8)L[i]) return true;
        if (s[i] > (u8)L[i]) return false;
    }
    return false; /* S == L */
}

bool launchcore_ed25519_check_one(const uint8_t signature[64], const uint8_t public_key[32],
    const uint8_t *message, size_t message_len)
{
    gf p[4], q[4];
    u8 h[64], t[32];
    if (!scalar_is_canonical(&signature[32])) return false;
    if (unpackneg(q, public_key) != 0) return false;   /* q = -A */
    sha512_stream_t sha;
    sha512_init(&sha);
    sha512_update(&sha, signature, 32u);                /* R */
    sha512_update(&sha, public_key, 32u);               /* A */
    sha512_update(&sha, message, message_len);          /* M */
    sha512_final(&sha, h);
    reduce(h);                                          /* k = H mod L */
    scalarmult(p, q, h);                                /* p = -k*A */
    scalarbase(q, &signature[32]);                      /* q = S*B */
    add(p, q);
    pack(t, p);
    return crypto_verify_32(signature, t) == 0;
}
