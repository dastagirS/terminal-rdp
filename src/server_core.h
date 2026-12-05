#ifndef TERMINAL_RDP_SERVER_CORE_H
#define TERMINAL_RDP_SERVER_CORE_H

#include <stdbool.h>
#include <stddef.h>

enum { SERVER_TEXT_MAX = 256, SERVER_MAX_APPS = 8 };

typedef enum {
  SERVER_STATE_IDLE = 0,
  SERVER_STATE_STREAMING = 1,
} server_state_t;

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

  char address[SERVER_TEXT_MAX];
  unsigned short http_port;
  unsigned short https_port;
  unsigned short rtsp_port;

  bool rtsp_plain;

  int width;
  int height;
  int fps;

  int codec_mode_support;
} server_config_t;

typedef struct {
  char method[8];
  char path[256];

  char query[1024];
} server_request_t;

typedef struct {
  server_config_t config;
  server_state_t state;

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

bool server_add_app(server_t *server, int id, const char *title);

bool server_parse_request_line(const char *line, server_request_t *request);

int server_handle(server_t *server, const server_request_t *request, const char *local_address,
                  char *body, size_t body_size);

#endif
