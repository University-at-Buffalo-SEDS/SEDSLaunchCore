/*
 * The bootloader's signature checks over files, for tests/host/signing_crosscheck.py:
 *
 *   signing_verify_cli image  <pubhex>[,<pubhex>...] <image>
 *   signing_verify_cli bundle <pubhex>[,<pubhex>...] <bundle>
 *
 * Exit status: 0 accepted, 1 refused, 2 usage or I/O error. Prints the
 * launchcore_image_status_t for images.
 */
#include "launchcore/bundle.h"
#include "launchcore/image.h"
#include "launchcore/signing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void platform_system_reset(void) {}

static launchcore_public_key_t keys[LAUNCHCORE_SIGNING_MAX_KEYS];
static size_t key_count;

const launchcore_public_key_t *launchcore_signing_public_keys(size_t *count)
{
    *count = key_count;
    return keys;
}

static int parse_keys(const char *text)
{
    while (*text != '\0' && key_count < LAUNCHCORE_SIGNING_MAX_KEYS) {
        for (size_t i = 0; i < 32u; ++i) {
            unsigned int byte;
            if (sscanf(&text[2u * i], "%2x", &byte) != 1) return -1;
            keys[key_count].key[i] = (uint8_t)byte;
        }
        ++key_count;
        text += 64;
        if (*text == ',') ++text;
    }
    return 0;
}

static unsigned char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *data = malloc(size > 0 ? (size_t)size : 1u);
    if (data == NULL || fread(data, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        free(data);
        return NULL;
    }
    fclose(f);
    *len = (size_t)size;
    return data;
}

int main(int argc, char **argv)
{
    if (argc != 4 || parse_keys(argv[2]) != 0) {
        fprintf(stderr, "usage: %s image|bundle <pubhex>[,...] <file>\n", argv[0]);
        return 2;
    }
    size_t len = 0;
    unsigned char *data = read_file(argv[3], &len);
    if (data == NULL) return 2;
    int result = 1;
    if (strcmp(argv[1], "image") == 0) {
        launchcore_image_header_t header;
        if (len < sizeof(header)) return 1;
        memcpy(&header, data, sizeof(header));
        launchcore_image_status_t status = launchcore_image_validate_header(&header);
        if (status == LAUNCHCORE_IMAGE_OK && header.header_size + (size_t)header.image_size != len) {
            status = LAUNCHCORE_IMAGE_ERR_SIZE;
        }
        if (status == LAUNCHCORE_IMAGE_OK) status = launchcore_image_validate(&header, data + header.header_size);
        if (status == LAUNCHCORE_IMAGE_OK) status = launchcore_image_authenticate(&header);
        printf("status %d\n", (int)status);
        result = status == LAUNCHCORE_IMAGE_OK ? 0 : 1;
    } else if (strcmp(argv[1], "bundle") == 0) {
        launchcore_bundle_header_t bundle;
        if (len >= sizeof(bundle)) {
            memcpy(&bundle, data, sizeof(bundle));
            uint8_t sha[32];
            if (launchcore_bundle_header_is_valid(&bundle, (uint32_t)len) && bundle.bootloader_size != 0u &&
                launchcore_sha256(data + bundle.bootloader_offset, bundle.bootloader_size, sha) &&
                memcmp(sha, bundle.bootloader_sha256, 32u) == 0 &&
                launchcore_bootloader_authenticate(bundle.bootloader_sha256, bundle.bootloader_version,
                    bundle.bootloader_size, bundle.bootloader_signature, bundle.bootloader_signature_size)) {
                result = 0;
            }
        }
        printf("bundle %s\n", result == 0 ? "accepted" : "refused");
    } else {
        result = 2;
    }
    free(data);
    return result;
}
