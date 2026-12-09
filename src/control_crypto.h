#ifndef TERMINAL_RDP_CONTROL_CRYPTO_H
#define TERMINAL_RDP_CONTROL_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool control_crypto_parse_key(const char *rikey_hex, unsigned char key[16]);

size_t control_crypto_decrypt(const char *rikey_hex, const uint8_t *packet, size_t size,
                              uint8_t *plain, size_t capacity);

#endif
