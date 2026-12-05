#include "encoder_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { kBackendMax = 2, kErrorMax = 256, kEvenDivisor = 2 };

static const encoder_backend_t *backends[kBackendMax];
static size_t backend_count = 0;

static void register_backends(void) {
  if (backend_count != 0) {
    return;
  }
#ifdef __linux__
  backends[backend_count++] = &encoder_backend_nvenc;
#endif
}

static encoder_t *open_backend(const encoder_backend_t *backend, encoder_config_t config,
                               char *error, size_t error_size) {
  void *state = backend->open(config, error, error_size);
  if (state == NULL) {
    return NULL;
  }
  encoder_t *encoder = calloc(1, sizeof *encoder);
  if (encoder == NULL) {
    backend->close(state);
    snprintf(error, error_size, "out of memory");
    return NULL;
  }
  encoder->backend = backend;
  encoder->state = state;
  return encoder;
}

encoder_t *encoder_create_named(const char *name, encoder_config_t config, char *error,
                                size_t error_size) {
  register_backends();
  if (config.width % kEvenDivisor != 0 || config.height % kEvenDivisor != 0) {
    snprintf(error, error_size, "encoder needs even dimensions, got %ux%u", config.width,
             config.height);
    return NULL;
  }
  for (size_t index = 0; index < backend_count; index++) {
    if (strcmp(backends[index]->name, name) != 0) {
      continue;
    }
    char reason[kErrorMax];
    reason[0] = '\0';
    if (!backends[index]->probe(reason, sizeof reason)) {
      snprintf(error, error_size, "%s: %s", name, reason);
      return NULL;
    }
    return open_backend(backends[index], config, error, error_size);
  }
  snprintf(error, error_size, "unknown encoder \"%s\"", name);
  return NULL;
}

encoder_t *encoder_create(encoder_config_t config, char *error, size_t error_size) {
  register_backends();

  if (config.width % kEvenDivisor != 0 || config.height % kEvenDivisor != 0) {
    snprintf(error, error_size, "encoder needs even dimensions, got %ux%u", config.width,
             config.height);
    return NULL;
  }
  if (backend_count == 0) {
    snprintf(error, error_size, "no video encoder backend is built for this platform");
    return NULL;
  }

  char reason[kErrorMax];
  size_t reported = 0;
  for (size_t index = 0; index < backend_count; index++) {
    reason[0] = '\0';
    if (!backends[index]->probe(reason, sizeof reason)) {
      reported += (size_t)snprintf(error + reported, error_size - reported, "%s%s: %s",
                                   reported != 0 ? "; " : "", backends[index]->name, reason);
      if (reported >= error_size) {
        break;
      }
      continue;
    }
    return open_backend(backends[index], config, error, error_size);
  }

  if (reported == 0) {
    snprintf(error, error_size, "no usable video encoder");
  }
  return NULL;
}

bool encoder_encode(encoder_t *encoder, const uint8_t *bgra, size_t bgra_stride,
                    const uint8_t **data, size_t *size, bool *keyframe) {
  return encoder->backend->encode(encoder->state, bgra, bgra_stride, data, size, keyframe);
}

void encoder_destroy(encoder_t *encoder) {
  if (encoder == NULL) {
    return;
  }
  encoder->backend->close(encoder->state);
  free(encoder);
}

const char *encoder_name(const encoder_t *encoder) {
  return encoder->backend->name;
}

void encoder_describe(char *out, size_t out_size) {
  register_backends();
  size_t written = 0;
  if (backend_count == 0) {
    snprintf(out, out_size, "none: no encoder backend is built for this platform\n");
    return;
  }
  for (size_t index = 0; index < backend_count; index++) {
    char reason[kErrorMax];
    reason[0] = '\0';
    bool usable = backends[index]->probe(reason, sizeof reason);
    written += (size_t)snprintf(out + written, out_size - written, "%s: %s\n",
                                backends[index]->name, usable ? "available" : reason);
    if (written >= out_size) {
      return;
    }
  }
}

void encoder_bgra_to_nv12(const uint8_t *bgra, size_t bgra_stride, uint8_t *nv12,
                          uint32_t width, uint32_t height) {
  if (width % kEvenDivisor != 0 || height % kEvenDivisor != 0) {
    return;
  }
  uint8_t *luma = nv12;
  uint8_t *chroma = nv12 + (size_t)width * height;

  for (uint32_t y = 0; y < height; y += 2) {
    const uint8_t *source0 = bgra + (size_t)y * bgra_stride;
    const uint8_t *source1 = source0 + bgra_stride;
    uint8_t *luma0 = luma + (size_t)y * width;
    uint8_t *luma1 = luma0 + width;
    uint8_t *chroma_row = chroma + (size_t)(y / 2) * width;

    for (uint32_t x = 0; x < width; x += 2) {
      int32_t sum_blue = 0;
      int32_t sum_green = 0;
      int32_t sum_red = 0;
      for (uint32_t row = 0; row < 2; row++) {
        const uint8_t *source = row == 0 ? source0 : source1;
        uint8_t *luma_row = row == 0 ? luma0 : luma1;
        for (uint32_t column = 0; column < 2; column++) {
          const uint8_t *pixel = source + ((size_t)x + column) * 4;
          int32_t blue = pixel[0];
          int32_t green = pixel[1];
          int32_t red = pixel[2];
          sum_blue += blue;
          sum_green += green;
          sum_red += red;
          int32_t luma_fixed = 54 * red + 183 * green + 19 * blue;
          luma_row[x + column] = (uint8_t)(16 + ((luma_fixed * 219) >> 16));
        }
      }

      int32_t blue = sum_blue / 4;
      int32_t green = sum_green / 4;
      int32_t red = sum_red / 4;
      int32_t luma_fixed = 54 * red + 183 * green + 19 * blue;
      int32_t blue_difference = 128 + ((((blue << 8) - luma_fixed) * 121) >> 16);
      int32_t red_difference = 128 + ((((red << 8) - luma_fixed) * 143) >> 16);
      chroma_row[x] = (uint8_t)(blue_difference < 0 ? 0 : (blue_difference > 255 ? 255 : blue_difference));
      chroma_row[x + 1] = (uint8_t)(red_difference < 0 ? 0 : (red_difference > 255 ? 255 : red_difference));
    }
  }
}
