#ifndef TERMINAL_RDP_RTSP_H
#define TERMINAL_RDP_RTSP_H

#include <stdbool.h>
#include <stddef.h>

enum {
  RTSP_METHOD_MAX = 16,
  RTSP_TARGET_MAX = 256,
  RTSP_CSEQ_MAX = 32,
  RTSP_SESSION_MAX = 64,
};

typedef struct {
  char method[RTSP_METHOD_MAX];
  char target[RTSP_TARGET_MAX];
  char cseq[RTSP_CSEQ_MAX];
  char session[RTSP_SESSION_MAX];
  long content_length;

  bool has_body;
} rtsp_request_t;

int rtsp_request_parse(const char *buffer, size_t length, rtsp_request_t *request);

size_t rtsp_response_build(int status, const char *reason, const char *cseq,
                           const char *extra_headers, const char *payload, char *output,
                           size_t capacity);

size_t rtsp_sdp_build(const char *sps_base64, const char *pps_base64, int width, int height,
                      int fps, int video_port, int audio_port, int control_port, char *output,
                      size_t capacity);

size_t rtsp_base64_encode(const unsigned char *input, size_t length, char *output,
                          size_t capacity);

#endif
