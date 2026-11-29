#ifndef TERMINAL_RDP_SERVER_IDENTITY_H
#define TERMINAL_RDP_SERVER_IDENTITY_H

#include <stdbool.h>
#include <stddef.h>

#include "moonlight_import.h"

// The certificate and key a serving host presents to clients. Clients pin this
// certificate, so it has to be stable across runs: it is generated once and then
// reused from the config directory.
typedef struct {
  char certificate_path[MAX_TEXT * 2];
  char key_path[MAX_TEXT * 2];
} server_identity_t;

// Generates the pair with the system openssl when missing, and fills identity.
// Never overwrites an existing identity: doing so would break every client that
// already pinned it.
bool server_identity_ensure(server_identity_t *identity, char *error, size_t error_size);

#endif
