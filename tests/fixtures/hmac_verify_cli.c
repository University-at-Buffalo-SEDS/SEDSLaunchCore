/*
 * Host helper for tests/host/test_sign_bootloader.py: verifies a
 * tools/sign_bootloader.py signature with LaunchCore's C implementation.
 *
 *   hmac_verify_cli <key-file> <bootloader.bin> <signature-file>
 *
 * Exit 0 when launchcore_verify_bootloader_signature_hmac() accepts, 1 when it
 * rejects, 2 on usage or I/O errors.
 */
#include "launchcore/hmac_sha256.h"
#include "launchcore/image.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    size_t cap = 4096u, used = 0u;
    unsigned char *buf = malloc(cap);
    while (buf != NULL) {
        size_t n = fread(buf + used, 1u, cap - used, f);
        used += n;
        if (used < cap) break;
        unsigned char *grown = realloc(buf, cap * 2u);
        if (grown == NULL) {
            free(buf);
            buf = NULL;
            break;
        }
        buf = grown;
        cap *= 2u;
    }
    fclose(f);
    *len = used;
    return buf;
}

static int parse_key(const unsigned char *text, size_t len, uint8_t *key, size_t *key_len)
{
    size_t start = 0u;
    while (start < len && isspace(text[start])) start++;
    while (len > start && isspace(text[len - 1u])) len--;
    if (len - start >= 2u && text[start] == '0' && (text[start + 1u] == 'x' || text[start + 1u] == 'X')) start += 2u;
    if ((len - start) % 2u != 0u || (len - start) / 2u > 64u) return 0;
    *key_len = (len - start) / 2u;
    for (size_t i = 0; i < *key_len; ++i) {
        char pair[3] = {(char)text[start + 2u * i], (char)text[start + 2u * i + 1u], 0};
        if (!isxdigit((unsigned char)pair[0]) || !isxdigit((unsigned char)pair[1])) return 0;
        key[i] = (uint8_t)strtoul(pair, NULL, 16);
    }
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: %s <key-file> <bootloader.bin> <signature-file>\n", argv[0]);
        return 2;
    }
    size_t key_text_len = 0u, image_len = 0u, sig_len = 0u;
    unsigned char *key_text = read_file(argv[1], &key_text_len);
    unsigned char *image = read_file(argv[2], &image_len);
    unsigned char *sig = read_file(argv[3], &sig_len);
    uint8_t key[64];
    size_t key_len = 0u;
    if (key_text == NULL || image == NULL || sig == NULL || !parse_key(key_text, key_text_len, key, &key_len)) {
        fprintf(stderr, "hmac_verify_cli: cannot read inputs\n");
        return 2;
    }
    uint8_t hash[32];
    launchcore_sha256(image, image_len, hash);
    int ok = launchcore_verify_bootloader_signature_hmac(hash, sig, (uint32_t)sig_len, key, key_len);
    free(key_text);
    free(image);
    free(sig);
    return ok ? 0 : 1;
}
