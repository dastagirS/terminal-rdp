#ifndef TERMINAL_RDP_ENCODER_INTERNAL_H
#define TERMINAL_RDP_ENCODER_INTERNAL_H

#include "encoder.h"

typedef struct {
  const char *name;

  bool (*probe)(char *reason, size_t reason_size);

  void *(*open)(encoder_config_t config, char *error, size_t error_size);
  bool (*encode)(void *state, const uint8_t *bgra, size_t bgra_stride,
                 const uint8_t **data, size_t *size, bool *keyframe);
  void (*close)(void *state);
} encoder_backend_t;

struct encoder {
  const encoder_backend_t *backend;
  void *state;
};

extern const encoder_backend_t encoder_backend_nvenc;

void encoder_bgra_to_nv12(const uint8_t *bgra, size_t bgra_stride, uint8_t *nv12,
                          uint32_t width, uint32_t height);

#endif
