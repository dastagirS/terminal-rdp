#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <CoreVideo/CoreVideo.h>

#include "Limelight.h"

typedef struct decoder decoder_t;

typedef void (*decoder_frame_callback)(void *context, CVPixelBufferRef frame,
                                       uint64_t presentation_time_us);

decoder_t *decoder_create(int video_format, int width, int height, char *error, size_t error_size);

#define DECODER_FATAL -2

int decoder_decode(decoder_t *decoder, PDECODE_UNIT unit, decoder_frame_callback on_frame,
                   void *context);

void decoder_destroy(decoder_t *decoder);
