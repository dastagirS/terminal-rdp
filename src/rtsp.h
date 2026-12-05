// Minimal RTSP server side: enough of RFC 2326 for the Moonlight handshake.
//
// The client sends OPTIONS, DESCRIBE, three SETUPs, ANNOUNCE and PLAY, and reads one
// reply per request. Requests carry no body except ANNOUNCE, whose SDP is not
// inspected: the mode and codec were already agreed in /launch.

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
  // Set when the method carries an SDP body; the body itself is skipped.
  bool has_body;
} rtsp_request_t;

// Parses a complete request from the buffer. Returns the number of bytes consumed, or
// 0 when the buffer does not hold a whole request yet, or -1 when it is malformed.
int rtsp_request_parse(const char *buffer, size_t length, rtsp_request_t *request);

// Writes a response. payload may be NULL. Returns the length, or 0 if it does not fit.
size_t rtsp_response_build(int status, const char *reason, const char *cseq,
                           const char *extra_headers, const char *payload, char *output,
                           size_t capacity);

// Builds the SDP a client needs before it will set up the streams. Parameter sets are
// base64 so the client can configure a decoder before the first keyframe.
size_t rtsp_sdp_build(const char *sps_base64, const char *pps_base64, int width, int height,
                      int fps, int video_port, int audio_port, int control_port, char *output,
                      size_t capacity);

// Base64 for the sprop-parameter-sets attribute; standard alphabet, no padding
// differences from what the client expects.
size_t rtsp_base64_encode(const unsigned char *input, size_t length, char *output,
                          size_t capacity);

#endif
