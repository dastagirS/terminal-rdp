#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "moonlight_import.h"

typedef struct {
  char *body;
  size_t length;
  long status;
} http_response_t;

typedef struct {
  double dns_ms;
  double connect_ms;
  double tls_ms;
  double write_ms;
  double ttfb_ms;
  double total_ms;
} http_timings_t;

typedef struct {
  const char *url;
  const char *client_cert_path;
  const char *client_key_path;
  const char *pinned_cert_path;
  long timeout_seconds;
} http_request_t;

bool http_get(const http_request_t *request, http_response_t *response, char *error,
              size_t error_size);

void http_response_free(http_response_t *response);

void http_timings_summary(http_timings_t *out, unsigned long long *request_count);

bool xml_attribute(const char *xml, const char *name, char *out, size_t out_size);

bool xml_tag_text(const char *xml, const char *tag, size_t offset, char *out, size_t out_size,
                  size_t *next_offset);

void http_query_identity(const identity_t *identity, const host_entry_t *host, char *out,
                         size_t out_size);
