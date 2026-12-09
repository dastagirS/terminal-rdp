#ifndef TERMINAL_RDP_CONTROL_STREAM_H
#define TERMINAL_RDP_CONTROL_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct control_stream control_stream_t;

typedef void (*control_stream_input_fn)(void *context, const uint8_t *packet, size_t size);

typedef struct {
  unsigned short port;
  control_stream_input_fn on_input;
  void *context;
} control_stream_config_t;

control_stream_t *control_stream_create(const control_stream_config_t *config, char *error,
                                        size_t error_size);

int control_stream_service(control_stream_t *stream, int timeout_ms);

bool control_stream_has_peer(const control_stream_t *stream);

uint64_t control_stream_packets_received(const control_stream_t *stream);

void control_stream_destroy(control_stream_t *stream);

#endif
