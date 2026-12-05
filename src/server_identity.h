#ifndef TERMINAL_RDP_SERVER_IDENTITY_H
#define TERMINAL_RDP_SERVER_IDENTITY_H

#include <stdbool.h>
#include <stddef.h>

enum { SERVER_PATH_MAX = 4096 };

typedef struct {
  char certificate_path[SERVER_PATH_MAX];
  char key_path[SERVER_PATH_MAX];
} server_identity_t;

bool server_identity_ensure(server_identity_t *identity, char *error, size_t error_size);

#endif
