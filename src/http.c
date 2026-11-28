#include "http.h"

#include "log.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t append_body(void *contents, size_t size, size_t count, void *user_data)
{
  http_response_t *response = user_data;
  size_t bytes = size * count;
  char *grown = realloc(response->body, response->length + bytes + 1);
  if (grown == NULL) {
    return 0;
  }
  response->body = grown;
  memcpy(response->body + response->length, contents, bytes);
  response->length += bytes;
  response->body[response->length] = '\0';
  return bytes;
}

static http_timings_t g_timings_total;
static unsigned long long g_request_count;

// curl reports cumulative times from the start of the request, so each phase is
// the difference between consecutive checkpoints. A phase the request never
// reached (no TLS on plain HTTP) reads as 0 rather than a negative time.
static double elapsed_since(double checkpoint, double previous)
{
  if (checkpoint <= 0 || checkpoint < previous) {
    return 0;
  }
  return (checkpoint - previous) * 1000.0;
}

// The query string carries the remote-input key, which is session encryption
// material. Logs keep the endpoint and drop the parameters.
static void endpoint_of(const char *url, char *out, size_t out_size)
{
  size_t length = strcspn(url, "?");
  if (length >= out_size) {
    length = out_size - 1;
  }
  memcpy(out, url, length);
  out[length] = '\0';
}

static void record_timings(CURL *handle, const char *url, long status)
{
  double name_lookup = 0;
  double connect = 0;
  double app_connect = 0;
  double pre_transfer = 0;
  double start_transfer = 0;
  double total = 0;
  curl_easy_getinfo(handle, CURLINFO_NAMELOOKUP_TIME, &name_lookup);
  curl_easy_getinfo(handle, CURLINFO_CONNECT_TIME, &connect);
  curl_easy_getinfo(handle, CURLINFO_APPCONNECT_TIME, &app_connect);
  curl_easy_getinfo(handle, CURLINFO_PRETRANSFER_TIME, &pre_transfer);
  curl_easy_getinfo(handle, CURLINFO_STARTTRANSFER_TIME, &start_transfer);
  curl_easy_getinfo(handle, CURLINFO_TOTAL_TIME, &total);

  // Without a TLS handshake APPCONNECT stays at 0, so the request-writing phase
  // starts where the connection completed.
  double handshake_end = app_connect > 0 ? app_connect : connect;

  http_timings_t timings = {
      .dns_ms = name_lookup * 1000.0,
      .connect_ms = elapsed_since(connect, name_lookup),
      .tls_ms = app_connect > 0 ? elapsed_since(app_connect, connect) : 0,
      .write_ms = elapsed_since(pre_transfer, handshake_end),
      .ttfb_ms = elapsed_since(start_transfer, pre_transfer),
      .total_ms = total * 1000.0,
  };

  char endpoint[512];
  endpoint_of(url, endpoint, sizeof(endpoint));
  log_info("http %s -> %ld: dns %.1f connect %.1f tls %.1f write %.1f ttfb %.1f total %.1f ms",
           endpoint, status, timings.dns_ms, timings.connect_ms, timings.tls_ms, timings.write_ms,
           timings.ttfb_ms, timings.total_ms);

  g_timings_total.dns_ms += timings.dns_ms;
  g_timings_total.connect_ms += timings.connect_ms;
  g_timings_total.tls_ms += timings.tls_ms;
  g_timings_total.write_ms += timings.write_ms;
  g_timings_total.ttfb_ms += timings.ttfb_ms;
  g_timings_total.total_ms += timings.total_ms;
  g_request_count++;
}

void http_timings_summary(http_timings_t *out, unsigned long long *request_count)
{
  if (out != NULL) {
    *out = g_timings_total;
  }
  if (request_count != NULL) {
    *request_count = g_request_count;
  }
}

bool http_get(const http_request_t *request, http_response_t *response, char *error,
              size_t error_size)
{
  memset(response, 0, sizeof(*response));
  // Fail closed: an HTTPS host is only reachable through its pinned certificate,
  // so a missing pin must not silently degrade into no verification at all.
  const bool is_https = strncmp(request->url, "https://", 8) == 0;
  if (is_https && (request->pinned_cert_path == NULL || request->pinned_cert_path[0] == '\0')) {
    snprintf(error, error_size, "no pinned server certificate for %s", request->url);
    return false;
  }
  if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
    snprintf(error, error_size, "libcurl failed to initialise");
    return false;
  }

  CURL *handle = curl_easy_init();
  if (handle == NULL) {
    snprintf(error, error_size, "libcurl failed to create a handle");
    curl_global_cleanup();
    return false;
  }

  struct curl_slist *headers = NULL;
  headers = curl_slist_append(headers, "Accept: application/xml");

  curl_easy_setopt(handle, CURLOPT_URL, request->url);
  curl_easy_setopt(handle, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, append_body);
  curl_easy_setopt(handle, CURLOPT_WRITEDATA, response);
  curl_easy_setopt(handle, CURLOPT_USERAGENT, "terminal-rdp");
  curl_easy_setopt(handle, CURLOPT_TIMEOUT, request->timeout_seconds > 0 ? request->timeout_seconds : 10L);
  curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(handle, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
  // macOS ships LibreSSL 3.3.6, whose TLS 1.3 client flight Sunshine's BoringSSL
  // rejects with a decode_error alert. TLS 1.2 works, so cap it rather than
  // depend on a Homebrew curl.
  curl_easy_setopt(handle, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2 | CURL_SSLVERSION_MAX_TLSv1_2);

  if (is_https) {
    // The host's own certificate is the only CA we trust; its name is the host's
    // name rather than the address we dial, so verification is against the pin.
    curl_easy_setopt(handle, CURLOPT_CAINFO, request->pinned_cert_path);
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, 0L);
  }
  if (request->client_cert_path != NULL) {
    curl_easy_setopt(handle, CURLOPT_SSLCERT, request->client_cert_path);
    curl_easy_setopt(handle, CURLOPT_SSLKEY, request->client_key_path);
  }

  CURLcode result = curl_easy_perform(handle);
  if (result != CURLE_OK) {
    // Timings are still worth recording on failure: they say which phase died.
    record_timings(handle, request->url, -1);
    snprintf(error, error_size, "%s: %s", request->url, curl_easy_strerror(result));
    curl_slist_free_all(headers);
    curl_easy_cleanup(handle);
    curl_global_cleanup();
    http_response_free(response);
    return false;
  }

  curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &response->status);
  record_timings(handle, request->url, response->status);
  curl_slist_free_all(headers);
  curl_easy_cleanup(handle);
  curl_global_cleanup();

  if (response->status < 200 || response->status >= 300) {
    snprintf(error, error_size, "%s: HTTP %ld%s%s", request->url, response->status,
             response->body != NULL ? ": " : "",
             response->body != NULL ? response->body : "");
    http_response_free(response);
    return false;
  }
  if (response->body == NULL) {
    response->body = calloc(1, 1);
    if (response->body == NULL) {
      snprintf(error, error_size, "out of memory");
      return false;
    }
  }
  return true;
}

void http_response_free(http_response_t *response)
{
  free(response->body);
  response->body = NULL;
  response->length = 0;
  response->status = 0;
}

bool xml_attribute(const char *xml, const char *name, char *out, size_t out_size)
{
  char pattern[64];
  snprintf(pattern, sizeof(pattern), "%s=\"", name);
  const char *start = strstr(xml, pattern);
  if (start == NULL) {
    return false;
  }
  start += strlen(pattern);
  const char *end = strchr(start, '"');
  if (end == NULL) {
    return false;
  }
  size_t length = (size_t)(end - start);
  if (length >= out_size) {
    length = out_size - 1;
  }
  memcpy(out, start, length);
  out[length] = '\0';
  return true;
}

bool xml_tag_text(const char *xml, const char *tag, size_t offset, char *out, size_t out_size,
                  size_t *next_offset)
{
  char opening[64];
  char closing[64];
  snprintf(opening, sizeof(opening), "<%s>", tag);
  snprintf(closing, sizeof(closing), "</%s>", tag);

  const char *start = strstr(xml + offset, opening);
  if (start == NULL) {
    return false;
  }
  start += strlen(opening);
  const char *end = strstr(start, closing);
  if (end == NULL) {
    return false;
  }
  size_t length = (size_t)(end - start);
  if (length >= out_size) {
    length = out_size - 1;
  }
  memcpy(out, start, length);
  out[length] = '\0';
  if (next_offset != NULL) {
    *next_offset = (size_t)(end - xml) + strlen(closing);
  }
  return true;
}

void http_query_identity(const identity_t *identity, const host_entry_t *host, char *out, size_t out_size)
{
  snprintf(out, out_size, "uniqueid=%s&uuid=%s", identity->unique_id, host->uuid);
}
