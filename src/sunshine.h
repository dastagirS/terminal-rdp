#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "moonlight_import.h"

#define MAX_APPS 64
#define SESSION_URL_MAX 512
#define RIKEY_MAX 33

typedef struct {
  unsigned short https_port;
  char hostname[MAX_TEXT];
  char version[MAX_TEXT];
  char pair_status[MAX_TEXT];
  char current_game[MAX_TEXT];
  int codec_mode_support;
} server_info_t;

typedef struct {
  char id[MAX_TEXT];
  char title[MAX_TEXT];
} app_entry_t;

typedef struct {
  int width;
  int height;
  int fps;
} stream_request_t;

typedef struct {
  char session_url[SESSION_URL_MAX];
  char rikey[RIKEY_MAX];
  unsigned int rikey_id;
} stream_session_t;

void sunshine_set_plain_http(bool plain);

bool sunshine_server_info(const identity_t *identity, const host_entry_t *host, server_info_t *info,
                          char *error, size_t error_size);

int sunshine_apps(const identity_t *identity, const host_entry_t *host, app_entry_t *apps, int max_apps,
                  char *error, size_t error_size);

bool sunshine_start_app(const identity_t *identity, const host_entry_t *host, const char *verb,
                        int app_id, const stream_request_t *request, unsigned int rikey_id,
                        const char *rikey, stream_session_t *session, char *error,
                        size_t error_size);

bool sunshine_cancel(const identity_t *identity, const host_entry_t *host, char *error,
                     size_t error_size);
