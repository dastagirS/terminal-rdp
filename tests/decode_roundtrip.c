// Decoder round trip: encode synthetic frames with VideoToolbox, repack them the
// way moonlight-common-c delivers them (Annex-B buffer list with SPS/PPS ahead of
// the keyframe), and confirm src/decoder.c decodes them back.
//
// This is the only way to exercise the decode path without a live host, and it
// checks the two things that break first: parameter-set handling and the
// Annex-B to length-prefixed rewrite.

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Limelight.h"
#include "decoder.h"

#define FRAME_WIDTH 320
#define FRAME_HEIGHT 240
#define FRAME_COUNT 12

static int failures;

static void check(bool condition, const char *what)
{
  if (!condition) {
    printf("FAIL %s\n", what);
    failures++;
  } else {
    printf("ok %s\n", what);
  }
}

static void append_start_code(unsigned char **cursor, size_t *remaining)
{
  const unsigned char code[4] = {0, 0, 0, 1};
  memcpy(*cursor, code, sizeof(code));
  *cursor += sizeof(code);
  *remaining -= sizeof(code);
}

// Splits a length-prefixed sample into Annex-B NALs, marking parameter sets.
static unsigned char *g_sps;
static size_t g_sps_size;
static unsigned char *g_pps;
static size_t g_pps_size;

// VideoToolbox may keep the parameter sets only in the format description rather
// than in the sample data, so they are pulled out explicitly and prepended to the
// keyframe the way moonlight-common-c delivers them.
static void capture_parameter_sets(CMSampleBufferRef sample_buffer)
{
  if (g_sps != NULL) {
    return;
  }
  CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample_buffer);
  if (format == NULL || CMFormatDescriptionGetMediaSubType(format) != kCMVideoCodecType_H264) {
    return;
  }
  size_t count = 0;
  int header_length = 0;
  if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 0, (const uint8_t **)&g_sps,
                                                         &g_sps_size, &count, &header_length) !=
      noErr) {
    g_sps = NULL;
    return;
  }
  const uint8_t *pps = NULL;
  if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 1, &pps, &g_pps_size, NULL,
                                                         NULL) == noErr) {
    g_pps = malloc(g_pps_size);
    if (g_pps != NULL) {
      memcpy(g_pps, pps, g_pps_size);
    }
  }
  // The pointers from the format description are owned by CoreMedia; copy the SPS.
  unsigned char *sps_copy = malloc(g_sps_size);
  if (sps_copy == NULL) {
    g_sps = NULL;
    return;
  }
  memcpy(sps_copy, g_sps, g_sps_size);
  g_sps = sps_copy;
}


static LENTRY *append_entry(LENTRY *head, LENTRY **tail, const unsigned char *nal,
                            size_t length, int buffer_type)
{
  LENTRY *entry = calloc(1, sizeof(*entry));
  if (entry == NULL) {
    return head;
  }
  entry->bufferType = buffer_type;
  size_t total = 4 + length;
  entry->data = malloc(total);
  if (entry->data == NULL) {
    free(entry);
    return head;
  }
  unsigned char *cursor = (unsigned char *)entry->data;
  size_t remaining = total;
  append_start_code(&cursor, &remaining);
  memcpy(cursor, nal, length);
  entry->length = (int)total;
  if (*tail == NULL) {
    head = entry;
  } else {
    (*tail)->next = entry;
  }
  *tail = entry;
  return head;
}

static LENTRY *build_entries(const unsigned char *data, size_t size, bool keyframe,
                             int *entry_count)
{
  LENTRY *head = NULL;
  LENTRY *tail = NULL;
  size_t offset = 0;
  int index = 0;

  if (keyframe && g_sps != NULL) {
    head = append_entry(head, &tail, g_sps, g_sps_size, BUFFER_TYPE_SPS);
    index++;
    if (g_pps != NULL) {
      head = append_entry(head, &tail, g_pps, g_pps_size, BUFFER_TYPE_PPS);
      index++;
    }
  }

  while (offset + 4 <= size) {
    uint32_t length = ((uint32_t)data[offset] << 24) | ((uint32_t)data[offset + 1] << 16) |
                      ((uint32_t)data[offset + 2] << 8) | data[offset + 3];
    offset += 4;
    if (length == 0 || offset + length > size) {
      break;
    }

    int buffer_type = BUFFER_TYPE_PICDATA;
    if (keyframe && data[offset] & 0x1F) {
      int nal_type = data[offset] & 0x1F;
      if (nal_type == 7) {
        buffer_type = BUFFER_TYPE_SPS;
      } else if (nal_type == 8) {
        buffer_type = BUFFER_TYPE_PPS;
      }
    }

    LENTRY *entry = calloc(1, sizeof(*entry));
    if (entry == NULL) {
      break;
    }
    entry->bufferType = buffer_type;
    size_t total = 4 + length;
    entry->data = malloc(total);
    if (entry->data == NULL) {
      free(entry);
      break;
    }
    unsigned char *cursor = (unsigned char *)entry->data;
    size_t remaining = total;
    append_start_code(&cursor, &remaining);
    memcpy(cursor, data + offset, length);
    entry->length = (int)total;
    if (tail == NULL) {
      head = entry;
    } else {
      tail->next = entry;
    }
    tail = entry;
    index++;
    offset += length;
  }

  *entry_count = index;
  return head;
}

static void free_entries(LENTRY *entry)
{
  while (entry != NULL) {
    LENTRY *next = entry->next;
    free(entry->data);
    free(entry);
    entry = next;
  }
}

typedef struct {
  CVPixelBufferRef frame;
  bool produced;
  int width;
  int height;
  unsigned char top_left[3];
  unsigned char bottom_left[3];
} decode_result_t;

static void on_frame(void *context, CVPixelBufferRef frame, uint64_t presentation_time_us)
{
  (void)presentation_time_us;
  decode_result_t *result = context;
  result->width = (int)CVPixelBufferGetWidth(frame);
  result->height = (int)CVPixelBufferGetHeight(frame);
  if (CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess) {
    unsigned char *base = CVPixelBufferGetBaseAddress(frame);
    size_t row_bytes = CVPixelBufferGetBytesPerRow(frame);
    // Decoder output is BGRA.
    memcpy(result->top_left, base + (size_t)20 * row_bytes + 20 * 4, 3);
    memcpy(result->bottom_left, base + (size_t)(result->height - 20) * row_bytes + 20 * 4, 3);
    CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);
  }
  result->produced = true;
}

typedef struct {
  unsigned char *data;
  size_t size;
  bool keyframe;
  int frame_number;
} encoded_sample_t;

static encoded_sample_t g_samples[FRAME_COUNT];
static int g_sample_count;
static void on_encoded_sample(void *output_ref_con, void *source_frame_ref_con, OSStatus status,
                              VTEncodeInfoFlags info_flags, CMSampleBufferRef sample_buffer)
{
  (void)output_ref_con;
  (void)source_frame_ref_con;
  (void)info_flags;
  if (status != noErr || sample_buffer == NULL || g_sample_count >= FRAME_COUNT) {
    return;
  }

  CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample_buffer);
  size_t size = CMBlockBufferGetDataLength(block);
  unsigned char *data = malloc(size);
  if (data == NULL) {
    return;
  }
  if (CMBlockBufferCopyDataBytes(block, 0, size, data) != noErr) {
    free(data);
    return;
  }

  CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample_buffer, false);
  bool keyframe = true;
  if (attachments != NULL && CFArrayGetCount(attachments) > 0) {
    CFDictionaryRef attachment = CFArrayGetValueAtIndex(attachments, 0);
    keyframe = !CFDictionaryContainsKey(attachment, kCMSampleAttachmentKey_NotSync);
  }

  if (keyframe) {
    capture_parameter_sets(sample_buffer);
  }

  encoded_sample_t *sample = &g_samples[g_sample_count++];
  sample->data = data;
  sample->size = size;
  sample->keyframe = keyframe;
  sample->frame_number = g_sample_count;
}

static CVPixelBufferRef make_frame(bool top_red)
{
  CVPixelBufferRef frame = NULL;
  if (CVPixelBufferCreate(kCFAllocatorDefault, FRAME_WIDTH, FRAME_HEIGHT,
                          kCVPixelFormatType_32BGRA, NULL, &frame) != kCVReturnSuccess) {
    return NULL;
  }
  CVPixelBufferLockBaseAddress(frame, 0);
  unsigned char *base = CVPixelBufferGetBaseAddress(frame);
  size_t row_bytes = CVPixelBufferGetBytesPerRow(frame);
  for (int y = 0; y < FRAME_HEIGHT; y++) {
    bool top = y < FRAME_HEIGHT / 2;
    unsigned char blue = top ? (top_red ? 0 : 255) : (top_red ? 255 : 0);
    unsigned char red = top ? (top_red ? 255 : 0) : (top_red ? 0 : 255);
    unsigned char *row = base + (size_t)y * row_bytes;
    for (int x = 0; x < FRAME_WIDTH; x++) {
      row[x * 4 + 0] = blue;
      row[x * 4 + 1] = 0;
      row[x * 4 + 2] = red;
      row[x * 4 + 3] = 255;
    }
  }
  CVPixelBufferUnlockBaseAddress(frame, 0);
  return frame;
}

int main(void)
{
  VTCompressionSessionRef encoder = NULL;
  OSStatus status = VTCompressionSessionCreate(
      kCFAllocatorDefault, FRAME_WIDTH, FRAME_HEIGHT, kCMVideoCodecType_H264, NULL, NULL, NULL,
      on_encoded_sample, NULL, &encoder);
  if (status != noErr || encoder == NULL) {
    printf("FAIL encoder creation (status %d)\n", (int)status);
    return 1;
  }

  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_ProfileLevel,
                       kVTProfileLevel_H264_Main_AutoLevel);
  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
  int32_t bitrate = 2000000;
  CFNumberRef bitrate_value = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &bitrate);
  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_AverageBitRate, bitrate_value);
  CFRelease(bitrate_value);

  for (int index = 0; index < FRAME_COUNT; index++) {
    CVPixelBufferRef frame = make_frame(index % 2 == 0);
    if (frame == NULL) {
      printf("FAIL frame allocation\n");
      VTCompressionSessionInvalidate(encoder);
      CFRelease(encoder);
      return 1;
    }
    CMTime presentation = CMTimeMake(index, 30);
    VTCompressionSessionEncodeFrame(encoder, frame, presentation, CMTimeMake(1, 30), NULL, NULL,
                                    NULL);
    CVPixelBufferRelease(frame);
  }
  VTCompressionSessionCompleteFrames(encoder, kCMTimeInvalid);
  VTCompressionSessionInvalidate(encoder);
  CFRelease(encoder);

  check(g_sample_count > 0, "encoder produced samples");

  decoder_t *decoder = NULL;
  decode_result_t result;
  memset(&result, 0, sizeof(result));
  bool decoded_any = false;
  int keyframe_seen = 0;

  for (int index = 0; index < g_sample_count; index++) {
    int entry_count = 0;
    LENTRY *entries = build_entries(g_samples[index].data, g_samples[index].size,
                                    g_samples[index].keyframe, &entry_count);
    if (entries == NULL) {
      continue;
    }
    if (g_samples[index].keyframe) {
      keyframe_seen++;
    }

    DECODE_UNIT unit;
    memset(&unit, 0, sizeof(unit));
    unit.frameNumber = g_samples[index].frame_number;
    unit.frameType = g_samples[index].keyframe ? FRAME_TYPE_IDR : FRAME_TYPE_PFRAME;
    unit.presentationTimeUs = (uint64_t)index * 33333;
    unit.bufferList = entries;
    unit.fullLength = 0;
    for (LENTRY *entry = entries; entry != NULL; entry = entry->next) {
      unit.fullLength += entry->length;
    }

    if (decoder == NULL) {
      char error[256];
      decoder = decoder_create(VIDEO_FORMAT_H264, FRAME_WIDTH, FRAME_HEIGHT, error, sizeof(error));
      if (decoder == NULL) {
        printf("FAIL decoder creation: %s\n", error);
        free_entries(entries);
        failures++;
        break;
      }
    }

    memset(&result, 0, sizeof(result));
    int decode_status = decoder_decode(decoder, &unit, on_frame, &result);
    if (decode_status != DR_OK) {
      printf("frame %d decode status %d\n", index, decode_status);
    }
    if (decode_status == DECODER_FATAL) {
      printf("FAIL decoder reported a fatal error on frame %d\n", index);
      failures++;
      free_entries(entries);
      break;
    }
    if (result.produced && !decoded_any) {
      decoded_any = true;
      check(result.width == FRAME_WIDTH && result.height == FRAME_HEIGHT,
            "decoded frame matches the source size");
      // Top half red, bottom half blue: allow for lossy compression and 4:2:0.
      bool top_red = result.top_left[2] > 150 && result.top_left[0] < 100;
      bool bottom_blue = result.bottom_left[0] > 150 && result.bottom_left[2] < 100;
      check(top_red, "top half decodes as red");
      check(bottom_blue, "bottom half decodes as blue");
    }
    free_entries(entries);
  }

  check(decoded_any, "at least one frame decoded");
  check(keyframe_seen > 0, "encoder emitted a keyframe");

  decoder_destroy(decoder);
  for (int index = 0; index < g_sample_count; index++) {
    free(g_samples[index].data);
  }

  printf(failures == 0 ? "ALL OK\n" : "FAILURES\n");
  return failures == 0 ? 0 : 1;
}
