// VideoToolbox decoding for the pull renderer.
//
// moonlight-common-c hands over decode units whose buffer list is Annex-B framed
// (each NAL keeps its own start code), so each unit is rewritten into the
// length-prefixed form VideoToolbox requires, and the parameter sets carried by
// the keyframe build the format description.

#include "decoder.h"

#include "log.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PARAMETER_SETS 3

typedef struct {
  const void *data;
  size_t size;
} parameter_set_t;

struct decoder {
  int video_format;
  CMVideoFormatDescriptionRef format_description;
  VTDecompressionSessionRef session;

  parameter_set_t parameter_sets[MAX_PARAMETER_SETS];
  unsigned char *parameter_set_storage[MAX_PARAMETER_SETS];
  int parameter_set_count;

  // Two buffers: the Annex-B scan reads from raw and writes length-prefixed data
  // into unit_buffer. Sharing one buffer is unsafe because replacing a 3-byte
  // start code with a 4-byte length grows the output ahead of the read position.
  unsigned char *raw_buffer;
  size_t raw_capacity;
  unsigned char *unit_buffer;
  size_t unit_capacity;

  // Set for the duration of one decoder_decode call; VideoToolbox keeps its own
  // refCon, so the frame has to be routed back through the decoder.
  struct decoder *active;
  CVPixelBufferRef decoded_frame;
  bool failed;
};

// Returns the length of the Annex-B start code at data (3 or 4), or 0.
static size_t start_code_length(const unsigned char *data, size_t size)
{
  if (size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1) {
    return 4;
  }
  if (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1) {
    return 3;
  }
  return 0;
}

static bool is_parameter_set(const LENTRY *entry)
{
  return entry->bufferType == BUFFER_TYPE_SPS || entry->bufferType == BUFFER_TYPE_PPS ||
         entry->bufferType == BUFFER_TYPE_VPS;
}

static void release_format(decoder_t *decoder)
{
  if (decoder->session != NULL) {
    VTDecompressionSessionInvalidate(decoder->session);
    CFRelease(decoder->session);
    decoder->session = NULL;
  }
  if (decoder->format_description != NULL) {
    CFRelease(decoder->format_description);
    decoder->format_description = NULL;
  }
  for (int index = 0; index < MAX_PARAMETER_SETS; index++) {
    free(decoder->parameter_set_storage[index]);
    decoder->parameter_set_storage[index] = NULL;
    decoder->parameter_sets[index].data = NULL;
    decoder->parameter_sets[index].size = 0;
  }
  decoder->parameter_set_count = 0;
}

// Keyframes repeat the parameter sets. Rebuilding the decoder session every
// keyframe would be wasteful, so only a genuine change replaces the format.
static bool parameter_sets_match(decoder_t *decoder, PDECODE_UNIT unit)
{
  int incoming = 0;
  for (PLENTRY entry = unit->bufferList; entry != NULL; entry = entry->next) {
    if (is_parameter_set(entry)) {
      incoming++;
    }
  }
  if (incoming != decoder->parameter_set_count) {
    return false;
  }

  int slot = 0;
  for (PLENTRY entry = unit->bufferList; entry != NULL; entry = entry->next) {
    if (!is_parameter_set(entry)) {
      continue;
    }
    size_t skip = start_code_length((const unsigned char *)entry->data, (size_t)entry->length);
    size_t payload = (size_t)entry->length - skip;
    if (payload != decoder->parameter_sets[slot].size ||
        memcmp(entry->data + skip, decoder->parameter_sets[slot].data, payload) != 0) {
      return false;
    }
    slot++;
  }
  return true;
}

static bool store_parameter_sets(decoder_t *decoder, PDECODE_UNIT unit, char *error,
                                 size_t error_size)
{
  int slot = 0;
  for (PLENTRY entry = unit->bufferList; entry != NULL && slot < MAX_PARAMETER_SETS;
       entry = entry->next) {
    if (!is_parameter_set(entry)) {
      continue;
    }
    size_t skip = start_code_length((const unsigned char *)entry->data, (size_t)entry->length);
    size_t payload = (size_t)entry->length - skip;
    if (payload == 0) {
      continue;
    }
    unsigned char *copy = malloc(payload);
    if (copy == NULL) {
      snprintf(error, error_size, "out of memory storing parameter sets");
      return false;
    }
    memcpy(copy, entry->data + skip, payload);
    decoder->parameter_set_storage[slot] = copy;
    decoder->parameter_sets[slot].data = copy;
    decoder->parameter_sets[slot].size = payload;
    slot++;
  }
  decoder->parameter_set_count = slot;
  return slot > 0;
}

static void on_decoded_frame(void *output_ref_con, void *source_frame_ref_con, OSStatus status,
                             VTDecodeInfoFlags info_flags, CVImageBufferRef image_buffer,
                             CMTime presentation_time_stamp, CMTime presentation_duration)
{
  (void)source_frame_ref_con;
  (void)info_flags;
  (void)presentation_time_stamp;
  (void)presentation_duration;

  decoder_t *decoder = output_ref_con;
  if (status != noErr || image_buffer == NULL || decoder->decoded_frame != NULL) {
    return;
  }
  decoder->decoded_frame = (CVPixelBufferRef)CFRetain(image_buffer);
}

static bool create_session(decoder_t *decoder, char *error, size_t error_size)
{
  const uint8_t *set_data[MAX_PARAMETER_SETS];
  size_t set_sizes[MAX_PARAMETER_SETS];
  for (int index = 0; index < decoder->parameter_set_count; index++) {
    set_data[index] = decoder->parameter_sets[index].data;
    set_sizes[index] = decoder->parameter_sets[index].size;
  }

  OSStatus status;
  if ((decoder->video_format & VIDEO_FORMAT_MASK_H264) != 0) {
    status = CMVideoFormatDescriptionCreateFromH264ParameterSets(
        kCFAllocatorDefault, decoder->parameter_set_count, set_data, set_sizes, 4,
        &decoder->format_description);
  } else {
    status = CMVideoFormatDescriptionCreateFromHEVCParameterSets(
        kCFAllocatorDefault, decoder->parameter_set_count, set_data, set_sizes, 4, NULL,
        &decoder->format_description);
  }
  if (status != noErr || decoder->format_description == NULL) {
    snprintf(error, error_size, "format description failed (status %d)", (int)status);
    return false;
  }

  int32_t pixel_format = kCVPixelFormatType_32BGRA;
  CFNumberRef pixel_format_value =
      CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pixel_format);
  CFMutableDictionaryRef surface_properties = CFDictionaryCreateMutable(
      kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  const void *keys[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferIOSurfacePropertiesKey};
  const void *values[] = {pixel_format_value, surface_properties};
  CFDictionaryRef attributes = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 2,
                                                  &kCFTypeDictionaryKeyCallBacks,
                                                  &kCFTypeDictionaryValueCallBacks);
  CFRelease(pixel_format_value);
  CFRelease(surface_properties);

  VTDecompressionOutputCallbackRecord callback_record = {
      .decompressionOutputCallback = on_decoded_frame,
      .decompressionOutputRefCon = decoder,
  };
  status = VTDecompressionSessionCreate(kCFAllocatorDefault, decoder->format_description, NULL,
                                        attributes, &callback_record, &decoder->session);
  CFRelease(attributes);
  if (status != noErr || decoder->session == NULL) {
    snprintf(error, error_size, "VTDecompressionSessionCreate failed (status %d)", (int)status);
    return false;
  }
  return true;
}

decoder_t *decoder_create(int video_format, int width, int height, char *error, size_t error_size)
{
  (void)width;
  (void)height;
  if ((video_format & (VIDEO_FORMAT_MASK_H264 | VIDEO_FORMAT_MASK_H265)) == 0) {
    snprintf(error, error_size, "no VideoToolbox decoder for video format 0x%x", video_format);
    return NULL;
  }
  decoder_t *decoder = calloc(1, sizeof(*decoder));
  if (decoder == NULL) {
    snprintf(error, error_size, "out of memory");
    return NULL;
  }
  decoder->video_format = video_format;
  return decoder;
}

void decoder_destroy(decoder_t *decoder)
{
  if (decoder == NULL) {
    return;
  }
  release_format(decoder);
  free(decoder->raw_buffer);
  free(decoder->unit_buffer);
  free(decoder);
}

// Rewrites the unit's NALs as length-prefixed data. Returns the byte count, or 0
// on failure.
//
// A single buffer entry can hold several NAL units (one packet may carry multiple
// slices), so the whole unit is scanned for start codes rather than prefixing each
// entry once. Start codes are 3 or 4 bytes and can straddle an entry boundary,
// which is why the entries are concatenated first.
static size_t serialize_unit(decoder_t *decoder, PDECODE_UNIT unit)
{
  size_t raw_size = 0;
  for (PLENTRY entry = unit->bufferList; entry != NULL; entry = entry->next) {
    raw_size += (size_t)entry->length;
  }
  if (raw_size == 0) {
    return 0;
  }

  if (raw_size > decoder->raw_capacity) {
    unsigned char *grown = realloc(decoder->raw_buffer, raw_size);
    if (grown == NULL) {
      return 0;
    }
    decoder->raw_buffer = grown;
    decoder->raw_capacity = raw_size;
  }
  // Worst case: every NAL is tiny and every start code shrinks from 3 to 4 bytes.
  size_t output_capacity = raw_size + raw_size / 3 + 8;
  if (output_capacity > decoder->unit_capacity) {
    unsigned char *grown = realloc(decoder->unit_buffer, output_capacity);
    if (grown == NULL) {
      return 0;
    }
    decoder->unit_buffer = grown;
    decoder->unit_capacity = output_capacity;
  }

  size_t offset = 0;
  for (PLENTRY entry = unit->bufferList; entry != NULL; entry = entry->next) {
    memcpy(decoder->raw_buffer + offset, entry->data, (size_t)entry->length);
    offset += (size_t)entry->length;
  }

  // Walk the raw stream: find a start code, note where the NAL starts, find the
  // next start code, then emit that span with a 4-byte length in front of it.
  size_t written = 0;
  size_t cursor = 0;
  bool have_nal = false;
  size_t nal_start = 0;

  while (cursor + 2 < raw_size) {
    size_t code = start_code_length(decoder->raw_buffer + cursor, raw_size - cursor);
    if (code == 0) {
      cursor++;
      continue;
    }
    if (have_nal && cursor > nal_start) {
      uint32_t length = (uint32_t)(cursor - nal_start);
      if (written + 4 + length > decoder->unit_capacity) {
        return 0;
      }
      unsigned char *destination = decoder->unit_buffer + written;
      destination[0] = (unsigned char)(length >> 24);
      destination[1] = (unsigned char)(length >> 16);
      destination[2] = (unsigned char)(length >> 8);
      destination[3] = (unsigned char)length;
      memcpy(destination + 4, decoder->raw_buffer + nal_start, length);
      written += 4 + length;
    }
    cursor += code;
    nal_start = cursor;
    have_nal = true;
  }

  if (have_nal && raw_size > nal_start) {
    uint32_t length = (uint32_t)(raw_size - nal_start);
    if (written + 4 + length > decoder->unit_capacity) {
      return 0;
    }
    unsigned char *destination = decoder->unit_buffer + written;
    destination[0] = (unsigned char)(length >> 24);
    destination[1] = (unsigned char)(length >> 16);
    destination[2] = (unsigned char)(length >> 8);
    destination[3] = (unsigned char)length;
    memcpy(destination + 4, decoder->raw_buffer + nal_start, length);
    written += 4 + length;
  }

  return written;
}

int decoder_decode(decoder_t *decoder, PDECODE_UNIT unit, decoder_frame_callback on_frame,
                   void *context)
{
  if (decoder->failed) {
    return DECODER_FATAL;
  }

  bool has_parameter_sets = false;
  for (PLENTRY entry = unit->bufferList; entry != NULL; entry = entry->next) {
    if (is_parameter_set(entry)) {
      has_parameter_sets = true;
      break;
    }
  }

  if (has_parameter_sets && (decoder->session == NULL || !parameter_sets_match(decoder, unit))) {
    release_format(decoder);
    char error[256];
    if (!store_parameter_sets(decoder, unit, error, sizeof(error)) ||
        !create_session(decoder, error, sizeof(error))) {
      decoder->failed = true;
      return DECODER_FATAL;
    }
  }

  if (decoder->session == NULL) {
    // A non-keyframe before any parameter sets: the stream has to restart from a
    // keyframe rather than decode blind.
    return DR_NEED_IDR;
  }

  size_t size = serialize_unit(decoder, unit);
  if (size == 0) {
    return DR_OK;
  }

  CMBlockBufferRef block = NULL;
  if (CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, NULL, size, kCFAllocatorDefault,
                                         NULL, 0, size, 0, &block) != noErr ||
      block == NULL) {
    return DECODER_FATAL;
  }
  if (CMBlockBufferReplaceDataBytes(decoder->unit_buffer, block, 0, size) != noErr) {
    CFRelease(block);
    return DECODER_FATAL;
  }

  // VideoToolbox wants real timing information; a timing-entry-free sample is
  // rejected by the decoder even though CMSampleBufferCreateReady accepts it.
  CMSampleTimingInfo timing = {
      .duration = CMTimeMake(1, 1000000),
      .presentationTimeStamp = CMTimeMake((int64_t)unit->presentationTimeUs, 1000000),
      .decodeTimeStamp = kCMTimeInvalid,
  };
  CMSampleBufferRef sample = NULL;
  OSStatus status = CMSampleBufferCreateReady(kCFAllocatorDefault, block,
                                              decoder->format_description, 1, 1, &timing, 1,
                                              &size, &sample);
  CFRelease(block);
  if (status != noErr || sample == NULL) {
    return DECODER_FATAL;
  }

  decoder->decoded_frame = NULL;
  status = VTDecompressionSessionDecodeFrame(decoder->session, sample, 0, NULL, NULL);
  CFRelease(sample);
  // Waiting here keeps decode ordered and lets the frame be handed back
  // synchronously; the receive side is a separate thread, so it never blocks on
  // this call.
  VTDecompressionSessionWaitForAsynchronousFrames(decoder->session);

  if (status != noErr) {
    log_error("decoder: VTDecompressionSessionDecodeFrame failed (status %d)", (int)status);
    return DR_NEED_IDR;
  }
  if (decoder->decoded_frame == NULL) {
    return DR_OK;
  }

  if (on_frame != NULL) {
    on_frame(context, decoder->decoded_frame, (uint64_t)unit->presentationTimeUs);
  }
  CFRelease(decoder->decoded_frame);
  decoder->decoded_frame = NULL;
  return DR_OK;
}
