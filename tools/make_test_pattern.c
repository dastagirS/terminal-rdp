// Generates src/test_pattern.c: a short H.264 loop that the serve command streams
// until real screen capture exists.
//
// Build and run on macOS with the same frameworks the client links:
//   cc -O2 -framework VideoToolbox -framework CoreMedia -framework CoreVideo \
//      -framework CoreFoundation tools/make_test_pattern.c -o /tmp/make_test_pattern
//   /tmp/make_test_pattern > src/test_pattern.c
//
// The output is a build input, generated here because a real encoder is available
// only on macOS and only the canned frames need it: the Linux server just replays
// these bytes.

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>

enum {
  kWidth = 1280,
  kHeight = 720,
  kFrameCount = 30,
  kFps = 60,
  kBitrate = 3000000,
};

typedef struct {
  unsigned char *data;
  size_t size;
  bool keyframe;
} sample_t;

static sample_t g_samples[kFrameCount];
static int g_sample_count;

static unsigned char *g_sps;
static size_t g_sps_size;
static unsigned char *g_pps;
static size_t g_pps_size;

static unsigned char *copy_bytes(const void *source, size_t size)
{
  unsigned char *copy = malloc(size);
  if (copy != NULL) {
    memcpy(copy, source, size);
  }
  return copy;
}

static void capture_parameter_sets(CMSampleBufferRef sample)
{
  if (g_sps != NULL) {
    return;
  }
  CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
  if (format == NULL) {
    return;
  }
  const uint8_t *sps = NULL;
  size_t sps_size = 0;
  size_t count = 0;
  int header_length = 0;
  if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 0, &sps, &sps_size, &count,
                                                         &header_length) != noErr ||
      sps_size == 0) {
    return;
  }
  g_sps = copy_bytes(sps, sps_size);
  g_sps_size = sps_size;

  const uint8_t *pps = NULL;
  size_t pps_size = 0;
  if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 1, &pps, &pps_size, NULL,
                                                         NULL) == noErr &&
      pps_size > 0) {
    g_pps = copy_bytes(pps, pps_size);
    g_pps_size = pps_size;
  }
}

static void on_sample(void *output_ref_con, void *source_frame_ref_con, OSStatus status,
                      VTEncodeInfoFlags info_flags, CMSampleBufferRef sample)
{
  (void)output_ref_con;
  (void)source_frame_ref_con;
  (void)info_flags;
  if (status != noErr || sample == NULL || g_sample_count >= kFrameCount) {
    return;
  }

  CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
  size_t size = CMBlockBufferGetDataLength(block);
  if (size == 0) {
    return;
  }
  unsigned char *data = malloc(size);
  if (data == NULL) {
    return;
  }
  if (CMBlockBufferCopyDataBytes(block, 0, size, data) != noErr) {
    free(data);
    return;
  }

  CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample, false);
  bool keyframe = true;
  if (attachments != NULL && CFArrayGetCount(attachments) > 0) {
    CFDictionaryRef attachment = CFArrayGetValueAtIndex(attachments, 0);
    keyframe = !CFDictionaryContainsKey(attachment, kCMSampleAttachmentKey_NotSync);
  }
  if (keyframe) {
    capture_parameter_sets(sample);
  }

  g_samples[g_sample_count].data = data;
  g_samples[g_sample_count].size = size;
  g_samples[g_sample_count].keyframe = keyframe;
  g_sample_count++;
}

// A pattern that survives compression at a small size: dark background, a bright
// bar that moves, and a block that changes colour every frame so a frozen decoder
// is obvious on screen.
static CVPixelBufferRef make_frame(int index)
{
  CVPixelBufferRef frame = NULL;
  if (CVPixelBufferCreate(kCFAllocatorDefault, kWidth, kHeight, kCVPixelFormatType_32BGRA, NULL,
                          &frame) != kCVReturnSuccess) {
    return NULL;
  }
  CVPixelBufferLockBaseAddress(frame, 0);
  unsigned char *base = CVPixelBufferGetBaseAddress(frame);
  size_t row_bytes = CVPixelBufferGetBytesPerRow(frame);

  const int bar_width = 120;
  const int bar_x = (int)((long)index * (kWidth - bar_width) / kFrameCount);

  for (int y = 0; y < kHeight; y++) {
    unsigned char *row = base + (size_t)y * row_bytes;
    for (int x = 0; x < kWidth; x++) {
      // BGRA. Vertical gradient, dark at the top.
      unsigned char value = (unsigned char)(20 + (y * 60) / kHeight);
      unsigned char blue = value;
      unsigned char green = (unsigned char)(value / 2);
      unsigned char red = 0;

      if (x >= bar_x && x < bar_x + bar_width) {
        blue = 255;
        green = 255;
        red = 255;
      }
      // A colour square that steps through the palette, so each frame differs even
      // where the bar has not reached yet.
      if (x >= 40 && x < 360 && y >= 40 && y < 360) {
        blue = (unsigned char)((index * 37) % 256);
        green = (unsigned char)((index * 71) % 256);
        red = (unsigned char)((index * 113) % 256);
      }

      row[x * 4 + 0] = blue;
      row[x * 4 + 1] = green;
      row[x * 4 + 2] = red;
      row[x * 4 + 3] = 255;
    }
  }
  CVPixelBufferUnlockBaseAddress(frame, 0);
  return frame;
}

// Converts one encoder output sample, whose NAL units are length-prefixed, into
// Annex-B with a start code per NAL, adding the parameter sets to a keyframe.
static unsigned char *to_annex_b(const unsigned char *data, size_t size, bool keyframe,
                                 size_t *out_size)
{
  size_t capacity = size + 64 + g_sps_size + g_pps_size;
  unsigned char *out = malloc(capacity);
  if (out == NULL) {
    return NULL;
  }
  size_t used = 0;

  if (keyframe && g_sps != NULL) {
    static const unsigned char start_code[4] = {0x00, 0x00, 0x00, 0x01};
    memcpy(out + used, start_code, 4);
    used += 4;
    memcpy(out + used, g_sps, g_sps_size);
    used += g_sps_size;
    if (g_pps != NULL) {
      memcpy(out + used, start_code, 4);
      used += 4;
      memcpy(out + used, g_pps, g_pps_size);
      used += g_pps_size;
    }
  }

  size_t offset = 0;
  while (offset + 4 <= size) {
    size_t length = ((size_t)data[offset] << 24) | ((size_t)data[offset + 1] << 16) |
                    ((size_t)data[offset + 2] << 8) | (size_t)data[offset + 3];
    offset += 4;
    if (length == 0 || offset + length > size || used + 4 + length > capacity) {
      free(out);
      return NULL;
    }
    static const unsigned char start_code[4] = {0x00, 0x00, 0x00, 0x01};
    memcpy(out + used, start_code, 4);
    used += 4;
    memcpy(out + used, data + offset, length);
    used += length;
    offset += length;
  }

  *out_size = used;
  return out;
}

int main(void)
{
  VTCompressionSessionRef encoder = NULL;
  if (VTCompressionSessionCreate(kCFAllocatorDefault, kWidth, kHeight, kCMVideoCodecType_H264,
                                 NULL, NULL, NULL, on_sample, NULL, &encoder) != noErr ||
      encoder == NULL) {
    fprintf(stderr, "encoder creation failed\n");
    return 1;
  }

  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_ProfileLevel,
                       kVTProfileLevel_H264_Main_AutoLevel);
  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
  int32_t bitrate = kBitrate;
  CFNumberRef bitrate_value = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &bitrate);
  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_AverageBitRate, bitrate_value);
  CFRelease(bitrate_value);
  int32_t keyframe_interval = kFrameCount;
  CFNumberRef interval_value =
      CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &keyframe_interval);
  VTSessionSetProperty(encoder, kVTCompressionPropertyKey_MaxKeyFrameInterval, interval_value);
  CFRelease(interval_value);

  for (int index = 0; index < kFrameCount; index++) {
    CVPixelBufferRef frame = make_frame(index);
    if (frame == NULL) {
      fprintf(stderr, "frame allocation failed at %d\n", index);
      return 1;
    }
    CMTime presentation = CMTimeMake(index, kFps);
    VTCompressionSessionEncodeFrame(encoder, frame, presentation, CMTimeMake(1, kFps), NULL, NULL,
                                    NULL);
    CVPixelBufferRelease(frame);
  }
  VTCompressionSessionCompleteFrames(encoder, kCMTimeInvalid);
  VTCompressionSessionInvalidate(encoder);
  CFRelease(encoder);

  if (g_sample_count == 0 || g_sps == NULL) {
    fprintf(stderr, "encoder produced no usable samples\n");
    return 1;
  }

  // Annex-B payloads, kept in one blob with an offset table.
  unsigned char **frames = calloc((size_t)g_sample_count, sizeof(*frames));
  size_t *sizes = calloc((size_t)g_sample_count, sizeof(*sizes));
  size_t total = 0;
  if (frames == NULL || sizes == NULL) {
    return 1;
  }
  for (int index = 0; index < g_sample_count; index++) {
    frames[index] = to_annex_b(g_samples[index].data, g_samples[index].size,
                               g_samples[index].keyframe, &sizes[index]);
    if (frames[index] == NULL) {
      fprintf(stderr, "conversion failed at %d\n", index);
      return 1;
    }
    total += sizes[index];
  }

  printf("// Generated by tools/make_test_pattern.c; do not edit.\n");
  printf("//\n");
  printf("// %d frames of %dx%d H.264 at %d fps, %zu bytes in total.\n\n", g_sample_count, kWidth,
         kHeight, kFps, total);
  printf("#include \"test_pattern.h\"\n\n");
  printf("enum { kPatternWidth = %d, kPatternHeight = %d };\n\n", kWidth, kHeight);

  printf("static const unsigned char kParameterSps[] = {");
  for (size_t index = 0; index < g_sps_size; index++) {
    printf("0x%02x,", g_sps[index]);
  }
  printf("};\n\n");
  printf("static const unsigned char kParameterPps[] = {");
  if (g_pps != NULL) {
    for (size_t index = 0; index < g_pps_size; index++) {
      printf("0x%02x,", g_pps[index]);
    }
  }
  printf("};\n\n");

  printf("static const unsigned char kFrameData[] = {");
  for (int index = 0; index < g_sample_count; index++) {
    if (index == 0 || index % 16 == 0) {
      printf("\n");
    }
    for (size_t byte = 0; byte < sizes[index]; byte++) {
      printf("0x%02x,", frames[index][byte]);
      if ((byte + 1) % 16 == 0) {
        printf("\n");
      }
    }
  }
  printf("\n};\n\n");

  printf("static const test_pattern_frame_t kFrames[] = {\n");
  size_t offset = 0;
  for (int index = 0; index < g_sample_count; index++) {
    printf("    {kFrameData + %zu, %zu, %s},\n", offset, sizes[index],
           g_samples[index].keyframe ? "true" : "false");
    offset += sizes[index];
  }
  printf("};\n\n");

  printf("int test_pattern_width(void) { return kPatternWidth; }\n\n");
  printf("int test_pattern_height(void) { return kPatternHeight; }\n\n");
  printf("int test_pattern_fps(void) { return %d; }\n\n", kFps);
  printf("int test_pattern_frame_count(void) { return (int)(sizeof(kFrames) / sizeof(kFrames[0])); }\n\n");
  printf("const test_pattern_frame_t *test_pattern_frames(void) { return kFrames; }\n\n");
  printf("const unsigned char *test_pattern_sps(size_t *size)\n{\n  *size = sizeof(kParameterSps);\n"
         "  return kParameterSps;\n}\n\n");
  printf("const unsigned char *test_pattern_pps(size_t *size)\n{\n  *size = sizeof(kParameterPps);\n"
         "  return kParameterPps;\n}\n");

  for (int index = 0; index < g_sample_count; index++) {
    free(frames[index]);
  }
  free(frames);
  free(sizes);
  for (int index = 0; index < g_sample_count; index++) {
    free(g_samples[index].data);
  }
  free(g_sps);
  free(g_pps);
  return 0;
}
