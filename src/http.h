#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "moonlight_import.h"

typedef struct {
  char *body;
  size_t length;
  long status;
} http_response_t;

// Time spent in each phase of one HTTP request, in milliseconds. The split
// matters because the fixes differ: slow DNS needs a host entry, slow connect
// means the host is off or the network is blocking, slow TLS is a certificate or
// version negotiation problem, slow time-to-first-byte is the host being busy.
typedef struct {
  double dns_ms;
  double connect_ms;   // TCP connect, excluding name resolution
  double tls_ms;       // TLS handshake; 0 for plain HTTP
  double write_ms;     // sending the request once the connection is usable
  double ttfb_ms;      // waiting for the first response byte
  double total_ms;
} http_timings_t;

typedef struct {
  const char *url;
  const char *client_cert_path;   // NULL for plain hosts that need no identity
  const char *client_key_path;
  const char *pinned_cert_path;   // host certificate used as the only trusted CA
  long timeout_seconds;
} http_request_t;

// Returns false with error set on transport failures and non-2xx statuses.
bool http_get(const http_request_t *request, http_response_t *response, char *error,
              size_t error_size);

void http_response_free(http_response_t *response);

// Phase breakdown of every request made in this process, summed. Lets a session
// summary show what the control plane cost without re-measuring anything.
void http_timings_summary(http_timings_t *out, unsigned long long *request_count);

// Extracts an attribute value from the first occurrence of name="value" in xml.
bool xml_attribute(const char *xml, const char *name, char *out, size_t out_size);

// Extracts the text of the first <tag> element at or after offset. Returns true
// and updates offset past the closing tag when found.
bool xml_tag_text(const char *xml, const char *tag, size_t offset, char *out, size_t out_size,
                  size_t *next_offset);

// Formats the query string Sunshine expects: uniqueid plus the host uuid.
void http_query_identity(const identity_t *identity, const host_entry_t *host, char *out,
                         size_t out_size);
