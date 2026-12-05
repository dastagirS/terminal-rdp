#pragma once

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

#define MAX_HOSTS 16
#define MAX_TEXT 256

typedef struct {
  char name[MAX_TEXT];
  char address[MAX_TEXT];
  unsigned short http_port;
  char uuid[MAX_TEXT];
  char server_cert_path[PATH_MAX];
} host_entry_t;

typedef struct {
  char config_dir[PATH_MAX];
  char identity_cert_path[PATH_MAX];
  char identity_key_path[PATH_MAX];
  char unique_id[MAX_TEXT];
} identity_t;

bool identity_import(identity_t *identity, char *error, size_t error_size);

int hosts_import(const identity_t *identity, host_entry_t *hosts, int max_hosts,
                 char *error, size_t error_size);

const host_entry_t *hosts_find(const host_entry_t *hosts, int count, const char *needle);
