#ifndef TERMINAL_RDP_SERVER_IDENTITY_H
#define TERMINAL_RDP_SERVER_IDENTITY_H

#include <stdbool.h>
#include <stddef.h>

// The certificate and key a serving host presents to clients. Clients pin this
// certificate, so it has to be stable across runs: it is generated once and then
// reused from the config directory.
enum { SERVER_PATH_MAX = 4096 };

typedef struct {
  char certificate_path[SERVER_PATH_MAX];
  char key_path[SERVER_PATH_MAX];
} server_identity_t;

// Generates the pair with the system openssl when missing, and fills identity.
// Never overwrites an existing identity: doing so would break every client that
// already pinned it.
bool server_identity_ensure(server_identity_t *identity, char *error, size_t error_size);

#endif
