#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <CoreVideo/CoreVideo.h>

#include "Limelight.h"

typedef struct decoder decoder_t;

// on_frame is called synchronously from decoder_decode; the CVPixelBuffer is only
// valid for the duration of the call.
typedef void (*decoder_frame_callback)(void *context, CVPixelBufferRef frame,
                                       uint64_t presentation_time_us);

// Creates a VideoToolbox decoder for VIDEO_FORMAT_H264 or VIDEO_FORMAT_H265.
// Returns NULL with error set when the platform has no decoder for that format.
decoder_t *decoder_create(int video_format, int width, int height, char *error, size_t error_size);

// Return values are the DR_* statuses LiCompleteVideoFrame expects, plus
// DECODER_FATAL for a decoder that cannot recover.
#define DECODER_FATAL -2

// Decodes one unit, handing any output frame to on_frame. Returns DR_OK,
// DR_NEED_IDR (the stream needs a keyframe) or DECODER_FATAL.
int decoder_decode(decoder_t *decoder, PDECODE_UNIT unit, decoder_frame_callback on_frame,
                   void *context);

void decoder_destroy(decoder_t *decoder);
