// Reading what Moonlight already knows.
//
// Pairing is deferred, so for now the client borrows Moonlight's identity and
// the hosts it has already paired with. Nothing is written back to Moonlight's
// preferences: values are copied out once into our own directory.
#pragma once

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

#define MAX_HOSTS 16
#define MAX_TEXT 256

// Named host_entry_t rather than host_t: CoreMedia/VideoToolbox pull in mach,
// which already defines host_t as a mach_port_t.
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

// Returns false and fills error when Moonlight's preferences are unreadable or
// an identity can't be written.
bool identity_import(identity_t *identity, char *error, size_t error_size);

// Fills hosts with at most max_hosts entries. Returns the count, or -1 with
// error set.
int hosts_import(const identity_t *identity, host_entry_t *hosts, int max_hosts,
                 char *error, size_t error_size);

// Finds a host by name, address or UUID prefix. Returns NULL when nothing
// matches.
const host_entry_t *hosts_find(const host_entry_t *hosts, int count, const char *needle);
