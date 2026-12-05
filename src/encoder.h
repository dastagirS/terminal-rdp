#ifndef TERMINAL_RDP_ENCODER_H
#define TERMINAL_RDP_ENCODER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct encoder encoder_t;

typedef struct {
  uint32_t width;
  uint32_t height;
  uint32_t fps;
  uint32_t bitrate_kbps;
} encoder_config_t;

encoder_t *encoder_create(encoder_config_t config, char *error, size_t error_size);

encoder_t *encoder_create_named(const char *name, encoder_config_t config, char *error,
                                size_t error_size);

bool encoder_encode(encoder_t *encoder, const uint8_t *bgra, size_t bgra_stride,
                    const uint8_t **data, size_t *size, bool *keyframe);

void encoder_destroy(encoder_t *encoder);

const char *encoder_name(const encoder_t *encoder);

void encoder_describe(char *out, size_t out_size);

#endif
