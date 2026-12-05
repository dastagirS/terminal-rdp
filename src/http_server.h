#ifndef TERMINAL_RDP_HTTP_SERVER_H
#define TERMINAL_RDP_HTTP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "server_core.h"

// A connection reduced to bytes. TLS backends and plain sockets both fit, and the
// HTTP framing stays testable with an in-memory pair.
typedef struct {
  ssize_t (*read)(void *context, void *buffer, size_t capacity);
  ssize_t (*write)(void *context, const void *buffer, size_t length);
  void *context;
} byte_stream_t;

typedef enum {
  HTTP_SERVER_KEEP_ALIVE = 0,
  HTTP_SERVER_CLOSE = 1,
  HTTP_SERVER_ERROR = 2,
} http_server_result_t;

// Reads one request, answers it through server_core, and writes the reply. Returns
// CLOSE when the peer asked for no keep-alive, which is the usual case for the
// Moonlight control requests.
http_server_result_t http_server_handle_one(server_t *server, const byte_stream_t *stream,
                                            const char *local_address,
                                            char *error, size_t error_size);

#endif
