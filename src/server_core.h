#ifndef TERMINAL_RDP_SERVER_CORE_H
#define TERMINAL_RDP_SERVER_CORE_H

#include <stdbool.h>
#include <stddef.h>

// The serve side of the Moonlight protocol, split from the transport so it can be
// tested without sockets, TLS or a display. Endpoints are answered here; a later
// layer owns the HTTP/TLS plumbing and the RTSP/control/video streams.

// Local text size: this header must not depend on the client headers, because the
// Linux build compiles the server without them.
enum { SERVER_TEXT_MAX = 256, SERVER_MAX_APPS = 8 };

typedef enum {
  SERVER_STATE_IDLE = 0,
  SERVER_STATE_STREAMING = 1,
} server_state_t;

// HTTP status codes this layer returns.
enum {
  SERVER_STATUS_OK = 200,
  SERVER_STATUS_BAD_REQUEST = 400,
  SERVER_STATUS_NOT_FOUND = 404,
  SERVER_STATUS_BUSY = 503,
};

typedef struct {
  int id;
  char title[SERVER_TEXT_MAX];
} server_app_t;

typedef struct {
  char hostname[SERVER_TEXT_MAX];
  char version[32];
  // Address put into the session URL, so a client is told where to reach RTSP.
  char address[SERVER_TEXT_MAX];
  unsigned short http_port;
  unsigned short https_port;
  unsigned short rtsp_port;
  // True when the RTSP listener is unencrypted, which the session URL has to say so
  // the client connects the same way.
  bool rtsp_plain;
  // Mode advertised when a launch request omits one.
  int width;
  int height;
  int fps;
  // Bitmask advertised to clients as ServerCodecModeSupport.
  int codec_mode_support;
} server_config_t;

typedef struct {
  char method[8];
  char path[256];
  // Everything after '?' in the request target, empty when there is none.
  char query[1024];
} server_request_t;

typedef struct {
  server_config_t config;
  server_state_t state;
  // 0 when idle.
  int running_app_id;
  char running_title[SERVER_TEXT_MAX];
  char session_id[40];
  char rikey[33];
  unsigned int rikey_id;
  int width;
  int height;
  int fps;
  unsigned long long launches;
  unsigned long long resumes;
  unsigned long long cancels;
  unsigned long long rejected;
  server_app_t apps[SERVER_MAX_APPS];
  int app_count;
} server_t;

void server_init(server_t *server, const server_config_t *config);

// Returns false when the table is full.
bool server_add_app(server_t *server, int id, const char *title);

// Parses "GET /launch?appid=1&mode=1280x720x60 HTTP/1.1" from a request line.
bool server_parse_request_line(const char *line, server_request_t *request);

// Answers one request. Returns the HTTP status and fills body on success. A body
// is always produced for the statuses this layer returns.
// local_address is the address the client reached this server on, and is what the
// session URL points back at. It may be empty, in which case config.address is used.
int server_handle(server_t *server, const server_request_t *request, const char *local_address,
                  char *body, size_t body_size);

#endif
