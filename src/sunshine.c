#include "sunshine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http.h"

// Stereo: channel mask 0x3, two channels, per
// SURROUNDAUDIOINFO_FROM_AUDIO_CONFIGURATION(AUDIO_CONFIGURATION_STEREO).
static const unsigned int kSurroundAudioInfoStereo = (0x3u << 16) | 2u;

// Asks for core protocol v1, which is what current Sunshine and GFE expect for
// encrypted video and control streams.
static const char *const kCoreVersion = "1";

// Timeouts mirror Moonlight: an app can take minutes to come up (Steam Big
// Picture in particular), while the control verbs are quick.
static const long kTimeoutLaunchSeconds = 120;
static const long kTimeoutControlSeconds = 30;

static bool reply_status_code(const char *xml, int *status)
{
  char text[16];
  if (!xml_attribute(xml, "status_code", text, sizeof(text))) {
    return false;
  }
  char *end = NULL;
  long value = strtol(text, &end, 10);
  if (end == text || *end != '\0') {
    return false;
  }
  *status = (int)value;
  return true;
}

// Every reply is <root status_code="...">; a non-200 status arrives over HTTP 200,
// so it has to be read out of the document rather than from the transport.
static bool check_reply(const char *body, const char *what, char *error, size_t error_size)
{
  int status = 0;
  if (!reply_status_code(body, &status)) {
    snprintf(error, error_size, "%s reply has no status_code", what);
    return false;
  }
  if (status == 200) {
    return true;
  }

  // Sunshine puts the reason in an attribute; GFE used a child element.
  char message[MAX_TEXT] = {0};
  if (!xml_attribute(body, "status_message", message, sizeof(message))) {
    xml_tag_text(body, "status_message", 0, message, sizeof(message), NULL);
  }
  snprintf(error, error_size, "%s failed: status_code=%d%s%s", what, status,
           message[0] != '\0' ? ", " : "", message);
  return false;
}

static bool g_plain_http;

void sunshine_set_plain_http(bool plain)
{
  g_plain_http = plain;
}

static bool https_request(const identity_t *identity, const host_entry_t *host, unsigned short https_port,
                          const char *path, const char *query, long timeout_seconds,
                          http_response_t *response, char *error, size_t error_size)
{
  char url[SESSION_URL_MAX];
  // An over-long query is reported rather than silently truncated, because a
  // truncated launch request looks like a host-side rejection.
  const char *scheme = g_plain_http ? "http" : "https";
  int written = query[0] != '\0'
                    ? snprintf(url, sizeof(url), "%s://%s:%u/%s?%s", scheme, host->address,
                               https_port, path, query)
                    : snprintf(url, sizeof(url), "%s://%s:%u/%s", scheme, host->address, https_port,
                               path);
  if (written < 0 || (size_t)written >= sizeof(url)) {
    snprintf(error, error_size, "%s query is too long", path);
    return false;
  }

  const http_request_t request = {
      .url = url,
      .client_cert_path = identity->identity_cert_path,
      .client_key_path = identity->identity_key_path,
      // A plain test host has no certificate to pin.
      .pinned_cert_path = g_plain_http ? NULL : host->server_cert_path,
      .timeout_seconds = timeout_seconds,
  };
  return http_get(&request, response, error, error_size);
}

bool sunshine_server_info(const identity_t *identity, const host_entry_t *host, server_info_t *info,
                          char *error, size_t error_size)
{
  memset(info, 0, sizeof(*info));
  info->https_port = 0;

  char query[MAX_TEXT * 2];
  http_query_identity(identity, host, query, sizeof(query));
  char url[SESSION_URL_MAX];
  int written = snprintf(url, sizeof(url), "http://%s:%u/serverinfo?%s", host->address,
                         host->http_port, query);
  if (written < 0 || (size_t)written >= sizeof(url)) {
    snprintf(error, error_size, "serverinfo URL is too long");
    return false;
  }

  // Plain HTTP: /serverinfo is pre-pairing and is what reveals the HTTPS port.
  const http_request_t request = {
      .url = url,
      .client_cert_path = NULL,
      .client_key_path = NULL,
      .pinned_cert_path = NULL,
      .timeout_seconds = 10,
  };
  http_response_t response;
  if (!http_get(&request, &response, error, error_size)) {
    return false;
  }

  char port_text[16];
  if (xml_tag_text(response.body, "HttpsPort", 0, port_text, sizeof(port_text), NULL)) {
    unsigned long parsed = strtoul(port_text, NULL, 10);
    if (parsed > 0 && parsed <= 65535) {
      info->https_port = (unsigned short)parsed;
    }
  }
  if (info->https_port == 0) {
    http_response_free(&response);
    snprintf(error, error_size, "%s did not report an HTTPS port", host->name);
    return false;
  }

  xml_tag_text(response.body, "hostname", 0, info->hostname, sizeof(info->hostname), NULL);
  xml_tag_text(response.body, "appversion", 0, info->version, sizeof(info->version), NULL);
  xml_tag_text(response.body, "PairStatus", 0, info->pair_status, sizeof(info->pair_status), NULL);
  xml_tag_text(response.body, "currentgame", 0, info->current_game, sizeof(info->current_game),
               NULL);

  char codec_text[32];
  if (xml_tag_text(response.body, "ServerCodecModeSupport", 0, codec_text, sizeof(codec_text),
                   NULL)) {
    long parsed = strtol(codec_text, NULL, 0);
    if (parsed > 0 && parsed <= 0x7FFFFFFF) {
      info->codec_mode_support = (int)parsed;
    }
  }
  http_response_free(&response);
  return true;
}

int sunshine_apps(const identity_t *identity, const host_entry_t *host, app_entry_t *apps, int max_apps,
                  char *error, size_t error_size)
{
  server_info_t info;
  if (!sunshine_server_info(identity, host, &info, error, error_size)) {
    return -1;
  }

  char query[MAX_TEXT * 2];
  http_query_identity(identity, host, query, sizeof(query));
  http_response_t response;
  if (!https_request(identity, host, info.https_port, "applist", query, kTimeoutControlSeconds,
                     &response, error, error_size)) {
    return -1;
  }
  if (!check_reply(response.body, "applist", error, error_size)) {
    http_response_free(&response);
    return -1;
  }

  size_t offset = 0;
  int count = 0;
  char title[MAX_TEXT];
  char identifier[MAX_TEXT];
  while (count < max_apps &&
         xml_tag_text(response.body, "AppTitle", offset, title, sizeof(title), &offset)) {
    if (!xml_tag_text(response.body, "ID", offset, identifier, sizeof(identifier), &offset)) {
      break;
    }
    snprintf(apps[count].id, sizeof(apps[count].id), "%s", identifier);
    snprintf(apps[count].title, sizeof(apps[count].title), "%s", title);
    count++;
  }
  http_response_free(&response);

  if (count == 0) {
    snprintf(error, error_size, "%s reported no applications", host->name);
    return -1;
  }
  return count;
}

static void random_rikey(char *rikey, unsigned int *rikey_id)
{
  unsigned char key[16];
  arc4random_buf(key, sizeof(key));
  arc4random_buf(rikey_id, sizeof(*rikey_id));
  for (size_t index = 0; index < sizeof(key); index++) {
    snprintf(rikey + index * 2, 3, "%02x", key[index]);
  }
}

// Validates a caller-supplied key and lowercases it, so a key echoed back from a
// previous launch request round-trips unchanged.
static bool parse_rikey(const char *rikey, char *normalised)
{
  size_t length = strlen(rikey);
  if (length != RIKEY_MAX - 1) {
    return false;
  }
  for (size_t index = 0; index < length; index++) {
    char digit = rikey[index];
    bool hex = (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f') ||
               (digit >= 'A' && digit <= 'F');
    if (!hex) {
      return false;
    }
    normalised[index] = (char)(digit >= 'A' && digit <= 'F' ? digit - 'A' + 'a' : digit);
  }
  normalised[length] = '\0';
  return true;
}

bool sunshine_start_app(const identity_t *identity, const host_entry_t *host, const char *verb,
                        int app_id, const stream_request_t *request, unsigned int rikey_id,
                        const char *rikey, stream_session_t *session, char *error,
                        size_t error_size)
{
  memset(session, 0, sizeof(*session));
  if (app_id <= 0) {
    snprintf(error, error_size, "an application id is required");
    return false;
  }
  if (request->width <= 0 || request->height <= 0 || request->fps <= 0) {
    snprintf(error, error_size, "stream request needs positive width, height and fps");
    return false;
  }

  char generated[RIKEY_MAX];
  if (rikey == NULL) {
    random_rikey(generated, &rikey_id);
    rikey = generated;
  } else if (!parse_rikey(rikey, generated)) {
    snprintf(error, error_size, "rikey must be 32 hex characters");
    return false;
  }
  snprintf(session->rikey, sizeof(session->rikey), "%s", generated);
  session->rikey_id = rikey_id;

  server_info_t info;
  if (!sunshine_server_info(identity, host, &info, error, error_size)) {
    return false;
  }

  // sops=0 keeps Sunshine from renegotiating the host's display mode; the mode is
  // carried in "mode" and the bitrate is negotiated later over RTSP.
  char query[1024];
  int written = snprintf(query, sizeof(query),
                         "appid=%d&mode=%dx%dx%d&additionalStates=1&sops=0&rikey=%s&rikeyid=%u"
                         "&localAudioPlayMode=0&surroundAudioInfo=%u&remoteControllersBitmap=0"
                         "&gcmap=0&gcpersist=0&corever=%s",
                         app_id, request->width, request->height, request->fps,
                         session->rikey, session->rikey_id, kSurroundAudioInfoStereo, kCoreVersion);
  if (written < 0 || (size_t)written >= sizeof(query)) {
    snprintf(error, error_size, "launch query is too long");
    return false;
  }

  http_response_t response;
  if (!https_request(identity, host, info.https_port, verb, query, kTimeoutLaunchSeconds, &response,
                     error, error_size)) {
    return false;
  }
  if (!check_reply(response.body, verb, error, error_size)) {
    http_response_free(&response);
    return false;
  }

  if (!xml_tag_text(response.body, "sessionUrl0", 0, session->session_url,
                    sizeof(session->session_url), NULL) ||
      session->session_url[0] == '\0') {
    http_response_free(&response);
    snprintf(error, error_size, "%s returned no session URL", verb);
    return false;
  }
  http_response_free(&response);
  return true;
}

bool sunshine_cancel(const identity_t *identity, const host_entry_t *host, char *error,
                     size_t error_size)
{
  server_info_t info;
  if (!sunshine_server_info(identity, host, &info, error, error_size)) {
    return false;
  }
  http_response_t response;
  if (!https_request(identity, host, info.https_port, "cancel", "", kTimeoutControlSeconds,
                     &response, error, error_size)) {
    return false;
  }
  bool ok = check_reply(response.body, "cancel", error, error_size);
  http_response_free(&response);
  return ok;
}
