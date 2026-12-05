#include "rtsp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { kRequestMaxBytes = 8192, kBase64Chars = 4 };

// H.264 Main profile, level 4.1: what the canned pattern is encoded with, and a level
// every decoder the client supports can handle.
static const char kProfileLevelIdMain[] = "4d0029";

static const char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// Finds a header by name, case-insensitively. The request line comes first, so the
// scan starts after it and stops at the blank line.
static bool header_value(const char *start, const char *end, const char *name, char *output,
                         size_t capacity)
{
  size_t name_length = strlen(name);
  const char *cursor = strstr(start, "\r\n");
  if (cursor == NULL || cursor >= end) {
    return false;
  }
  cursor += 2;

  while (cursor < end) {
    if (cursor[0] == '\r' && cursor[1] == '\n') {
      return false;
    }
    const char *line_end = strstr(cursor, "\r\n");
    if (line_end == NULL || line_end > end) {
      return false;
    }
    if ((size_t)(line_end - cursor) > name_length && strncasecmp(cursor, name, name_length) == 0 &&
        cursor[name_length] == ':') {
      const char *value = cursor + name_length + 1;
      while (value < line_end && *value == ' ') {
        value++;
      }
      size_t value_length = (size_t)(line_end - value);
      if (value_length >= capacity) {
        return false;
      }
      memcpy(output, value, value_length);
      output[value_length] = '\0';
      return true;
    }
    cursor = line_end + 2;
  }
  return false;
}

int rtsp_request_parse(const char *buffer, size_t length, rtsp_request_t *request)
{
  if (buffer == NULL || request == NULL || length == 0 || length > kRequestMaxBytes) {
    return -1;
  }
  memset(request, 0, sizeof(*request));

  const char *header_end = strstr(buffer, "\r\n\r\n");
  size_t header_length;
  if (header_end != NULL) {
    header_length = (size_t)(header_end - buffer) + 4;
  } else {
    // Bare LF endings are accepted, as the client's own parser does.
    const char *bare_end = strstr(buffer, "\n\n");
    if (bare_end == NULL) {
      if (strstr(buffer, "\r\n\r\n") == NULL && strchr(buffer, '\0') == NULL) {
        return 0;
      }
      return 0;
    }
    header_length = (size_t)(bare_end - buffer) + 2;
  }

  // Request line: METHOD target RTSP/1.0
  const char *line_end = strstr(buffer, "\r\n");
  if (line_end == NULL) {
    return -1;
  }
  const char *first_space = memchr(buffer, ' ', (size_t)(line_end - buffer));
  if (first_space == NULL) {
    return -1;
  }
  size_t method_length = (size_t)(first_space - buffer);
  if (method_length == 0 || method_length >= RTSP_METHOD_MAX) {
    return -1;
  }
  memcpy(request->method, buffer, method_length);
  request->method[method_length] = '\0';

  const char *target = first_space + 1;
  const char *second_space = memchr(target, ' ', (size_t)(line_end - target));
  if (second_space == NULL) {
    return -1;
  }
  size_t target_length = (size_t)(second_space - target);
  if (target_length == 0 || target_length >= RTSP_TARGET_MAX) {
    return -1;
  }
  memcpy(request->target, target, target_length);
  request->target[target_length] = '\0';

  if (!header_value(buffer, buffer + header_length, "CSeq", request->cseq, sizeof(request->cseq))) {
    return -1;
  }
  header_value(buffer, buffer + header_length, "Session", request->session,
               sizeof(request->session));

  char content_length[16];
  if (header_value(buffer, buffer + header_length, "Content-Length", content_length,
                   sizeof(content_length))) {
    request->content_length = strtol(content_length, NULL, 10);
    if (request->content_length > 0) {
      request->has_body = true;
    }
  }

  if (request->content_length < 0) {
    return -1;
  }
  size_t needed = header_length + (size_t)request->content_length;
  if (length < needed) {
    // The body is still arriving; the caller reads more before parsing again.
    return 0;
  }
  return (int)needed;
}

size_t rtsp_response_build(int status, const char *reason, const char *cseq,
                           const char *extra_headers, const char *payload, char *output,
                           size_t capacity)
{
  if (reason == NULL || cseq == NULL || output == NULL) {
    return 0;
  }
  size_t payload_length = payload == NULL ? 0 : strlen(payload);
  // One write, headers then payload: the client parses whatever one read returns, so
  // a DESCRIBE reply that arrives in two pieces can look like a reply with no body.
  int written = snprintf(output, capacity,
                         "RTSP/1.0 %d %s\r\n"
                         "CSeq: %s\r\n"
                         "%s%s",
                         status, reason, cseq, extra_headers == NULL ? "" : extra_headers,
                         extra_headers == NULL ? "" : "\r\n");
  if (written < 0 || (size_t)written >= capacity) {
    return 0;
  }
  if (payload_length > 0) {
    if ((size_t)written + payload_length >= capacity) {
      return 0;
    }
    memcpy(output + written, payload, payload_length);
    written += (int)payload_length;
    output[written] = '\0';
  }
  return (size_t)written;
}

size_t rtsp_base64_encode(const unsigned char *input, size_t length, char *output,
                          size_t capacity)
{
  if (input == NULL || output == NULL) {
    return 0;
  }
  size_t needed = ((length + 2) / 3) * kBase64Chars;
  if (needed + 1 > capacity) {
    return 0;
  }
  size_t in = 0;
  size_t out = 0;
  while (in + 3 <= length) {
    unsigned int value = ((unsigned int)input[in] << 16) | ((unsigned int)input[in + 1] << 8) |
                         (unsigned int)input[in + 2];
    output[out++] = kBase64Alphabet[(value >> 18) & 0x3F];
    output[out++] = kBase64Alphabet[(value >> 12) & 0x3F];
    output[out++] = kBase64Alphabet[(value >> 6) & 0x3F];
    output[out++] = kBase64Alphabet[value & 0x3F];
    in += 3;
  }
  size_t remaining = length - in;
  if (remaining > 0) {
    unsigned int value = (unsigned int)input[in] << 16;
    if (remaining == 2) {
      value |= (unsigned int)input[in + 1] << 8;
    }
    output[out++] = kBase64Alphabet[(value >> 18) & 0x3F];
    output[out++] = kBase64Alphabet[(value >> 12) & 0x3F];
    output[out++] = remaining == 2 ? kBase64Alphabet[(value >> 6) & 0x3F] : '=';
    output[out++] = '=';
  }
  output[out] = '\0';
  return out;
}

size_t rtsp_sdp_build(const char *sps_base64, const char *pps_base64, int width, int height,
                      int fps, int video_port, int audio_port, int control_port, char *output,
                      size_t capacity)
{
  if (sps_base64 == NULL || pps_base64 == NULL || output == NULL) {
    return 0;
  }
  // The client picks its codec by scanning this text: the HEVC VPS prefix and the AV1
  // rtpmap must be absent, or it would negotiate a format the server cannot produce.
  int written = snprintf(
      output, capacity,
      "v=0\r\n"
      "o=rtsp 0 0 IN IP4 0.0.0.0\r\n"
      "s=terminal-rdp\r\n"
      "t=0 0\r\n"
      "a=control:*\r\n"
      "m=video %d RTP/AVP 96\r\n"
      "a=rtpmap:96 H264/90000\r\n"
      "a=fmtp:96 packetization-mode=1;profile-level-id=%s;sprop-parameter-sets=%s,%s\r\n"
      "a=control:streamid=video\r\n"
      "a=x-nv-video[0].clientViewportWd:%d\r\n"
      "a=x-nv-video[0].clientViewportHt:%d\r\n"
      "a=x-nv-video[0].maxFPS:%d\r\n"
      "a=x-nv-video[0].packetSize:1024\r\n"
      "a=x-nv-video[0].refPicInvalidation:1\r\n"
      "m=audio %d RTP/AVP 97\r\n"
      "a=rtpmap:97 opus/48000/2\r\n"
      "a=control:streamid=audio\r\n"
      "a=fmtp:97 surround-params=2\r\n"
      "m=application %d RTP/AVP 0\r\n"
      "a=control:streamid=control\r\n",
      video_port, kProfileLevelIdMain, sps_base64, pps_base64, width, height, fps, audio_port,
      control_port);
  if (written < 0 || (size_t)written >= capacity) {
    return 0;
  }
  return (size_t)written;
}
