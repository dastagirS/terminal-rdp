// Tests for the serve-side protocol answers.
//
// The documents this server emits are parsed back with the client's own helpers
// (xml_tag_text, xml_attribute). A reply the client cannot read is a bug whether or
// not the strings look right.
//
// Every value comes from tests/fixtures.h and every request line is formatted from
// those fixtures, so no test repeats a port, id or key by hand.

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "fixtures.h"
#include "http.h"
#include "server_core.h"

static const int kStatusOk = 200;
// Long enough for the full launch query the client sends.
enum { kQueryBytes = 512, kLineBytes = 640, kBodyBytes = 4096, kTextBytes = 512 };

static int g_failures;

static void check(bool condition, const char *description)
{
  if (!condition) {
    printf("FAIL: %s\n", description);
    g_failures++;
  }
}

// Formats a request line with the guard the servers expect, so a fixture change
// cannot silently truncate a query.
static bool format_request(char *buffer, size_t capacity, const char *path, const char *query)
{
  int written = snprintf(buffer, capacity, "GET %s%s HTTP/1.1", path, query);
  return written > 0 && (size_t)written < capacity;
}

static bool format_launch_query(char *buffer, size_t capacity, const char *path, const char *mode,
                                const char *rikey, int rikey_id)
{
  char query[kQueryBytes];
  int written = snprintf(query, sizeof(query),
                         "?appid=%d&mode=%s&additionalStates=1&sops=0&rikey=%s&rikeyid=%d"
                         "&localAudioPlayMode=0&surroundAudioInfo=196610&remoteControllersBitmap=0"
                         "&gcmap=0&gcpersist=0&corever=1",
                         kFixtureAppId, mode, rikey, rikey_id);
  if (written <= 0 || (size_t)written >= sizeof(query)) {
    return false;
  }
  int line_length = snprintf(buffer, capacity, "GET %s%s HTTP/1.1", path, query);
  return line_length > 0 && (size_t)line_length < capacity;
}

static void make_server(server_t *server)
{
  server_config_t config;
  memset(&config, 0, sizeof(config));
  snprintf(config.hostname, sizeof(config.hostname), "%s", kFixtureHostname);
  snprintf(config.version, sizeof(config.version), "%s", kFixtureVersion);
  snprintf(config.address, sizeof(config.address), "%s", kFixtureAddress);
  config.http_port = kFixtureHttpPort;
  config.https_port = kFixtureHttpsPort;
  config.rtsp_port = kFixtureRtspPort;
  config.width = kFixtureWidth;
  config.height = kFixtureHeight;
  config.fps = kFixtureFps;
  config.codec_mode_support = kFixtureCodecModeSupport;

  server_init(server, &config);
  server_add_app(server, kFixtureAppId, kFixtureAppTitle);
}

static void test_server_info(server_t *server)
{
  server_request_t request;
  check(server_parse_request_line("GET /serverinfo?uuid=f&uniqueid=f HTTP/1.1", &request),
        "serverinfo request line parses");
  check(strcmp(request.path, "/serverinfo") == 0, "serverinfo path is split from the query");

  char body[kBodyBytes];
  int status = server_handle(server, &request, kFixtureAddress, body, sizeof(body));
  check(status == kStatusOk, "serverinfo answers 200");

  char text[kTextBytes];
  char expected[64];
  check(xml_tag_text(body, "HttpsPort", 0, text, sizeof(text), NULL), "client finds HttpsPort");
  snprintf(expected, sizeof(expected), "%d", kFixtureHttpsPort);
  check(strcmp(text, expected) == 0, "HttpsPort is the configured HTTPS port");
  check(xml_tag_text(body, "ServerCodecModeSupport", 0, text, sizeof(text), NULL),
        "client finds ServerCodecModeSupport");
  snprintf(expected, sizeof(expected), "%d", kFixtureCodecModeSupport);
  check(strcmp(text, expected) == 0, "codec support is advertised");
  check(xml_tag_text(body, "hostname", 0, text, sizeof(text), NULL), "client finds hostname");
  check(strcmp(text, kFixtureHostname) == 0, "hostname is the configured one");
  check(xml_tag_text(body, "PairStatus", 0, text, sizeof(text), NULL), "client finds PairStatus");
  check(xml_tag_text(body, "currentgame", 0, text, sizeof(text), NULL), "client finds currentgame");
  check(text[0] == '\0', "no game is reported while idle");
  check(xml_attribute(body, "status_code", text, sizeof(text)), "reply carries status_code");
  check(strcmp(text, "200") == 0, "status_code is 200");
}

static void test_app_list(server_t *server)
{
  server_request_t request;
  check(server_parse_request_line("GET /applist?uuid=f HTTP/1.1", &request), "applist parses");

  char body[kBodyBytes];
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == kStatusOk, "applist answers 200");

  // The same scan the client performs in sunshine_apps.
  char expected_id[64];
  snprintf(expected_id, sizeof(expected_id), "%d", kFixtureAppId);
  size_t offset = 0;
  int count = 0;
  char title[MAX_TEXT];
  char identifier[MAX_TEXT];
  while (xml_tag_text(body, "AppTitle", offset, title, sizeof(title), &offset)) {
    if (!xml_tag_text(body, "ID", offset, identifier, sizeof(identifier), &offset)) {
      break;
    }
    if (count == 0) {
      check(strcmp(title, kFixtureAppTitle) == 0, "first app title is the registered one");
      check(strcmp(identifier, expected_id) == 0, "first app keeps Sunshine's desktop id");
    }
    count++;
  }
  check(count == 1, "app list holds exactly the registered app");
}

static void test_launch_and_cancel(server_t *server)
{
  char mode[32];
  snprintf(mode, sizeof(mode), "%dx%dx%d", kFixtureWidth, kFixtureHeight, kFixtureFps);
  char line[kLineBytes];
  check(format_launch_query(line, sizeof(line), "/launch", mode, kFixtureRiKey, kFixtureRiKeyId),
        "launch request line formats");
  server_request_t request;
  check(server_parse_request_line(line, &request), "launch request line parses");

  char body[kBodyBytes];
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == kStatusOk, "launch answers 200");
  check(server->state == SERVER_STATE_STREAMING, "launch moves the server to streaming");
  check(server->running_app_id == kFixtureAppId, "launch records the running app");
  check(server->width == kFixtureWidth && server->height == kFixtureHeight &&
            server->fps == kFixtureFps,
        "launch adopts the requested mode");
  check(strcmp(server->rikey, kFixtureRiKey) == 0, "the client's rikey is adopted, not replaced");

  char text[kTextBytes];
  char expected[kTextBytes];
  snprintf(expected, sizeof(expected), "rtspenc://%s:%d", kFixtureAddress, kFixtureRtspPort);
  check(xml_tag_text(body, "sessionUrl0", 0, text, sizeof(text), NULL), "client finds sessionUrl0");
  check(strcmp(text, expected) == 0, "session URL points at the RTSP port");
  check(xml_tag_text(body, "gamesession", 0, text, sizeof(text), NULL), "client finds gamesession");
  check(text[0] != '\0', "gamesession is not empty");

  // The client verifies a cancel by re-reading /serverinfo, which must name the
  // running app while the session is live.
  server_request_t info;
  check(server_parse_request_line("GET /serverinfo HTTP/1.1", &info), "serverinfo parses");
  check(server_handle(server, &info, kFixtureAddress, body, sizeof(body)) == kStatusOk, "serverinfo answers 200");
  check(xml_tag_text(body, "currentgame", 0, text, sizeof(text), NULL), "client finds currentgame");
  check(strcmp(text, kFixtureAppTitle) == 0, "serverinfo reports the running app");
}

// A host reachable on several addresses must answer with the one the client used,
// otherwise the client is sent to an address that cannot work for it.
static void test_advertised_address(server_t *server)
{
  make_server(server);
  char mode[32];
  snprintf(mode, sizeof(mode), "%dx%dx%d", kFixtureWidth, kFixtureHeight, kFixtureFps);
  char line[kLineBytes];
  check(format_launch_query(line, sizeof(line), "/launch", mode, kFixtureRiKey, kFixtureRiKeyId),
        "launch line formats");
  server_request_t request;
  check(server_parse_request_line(line, &request), "launch parses");

  char body[kBodyBytes];
  char text[kTextBytes];
  char expected[kTextBytes];

  check(server_handle(server, &request, kFixturePeerAddress, body, sizeof(body)) == kStatusOk,
        "launch answers 200 with a peer address");
  snprintf(expected, sizeof(expected), "rtspenc://%s:%d", kFixturePeerAddress, kFixtureRtspPort);
  check(xml_tag_text(body, "sessionUrl0", 0, text, sizeof(text), NULL), "session URL present");
  check(strcmp(text, expected) == 0, "session URL uses the address the client reached");

  server_request_t info;
  check(server_parse_request_line("GET /serverinfo HTTP/1.1", &info), "serverinfo parses");
  check(server_handle(server, &info, kFixturePeerAddress, body, sizeof(body)) == kStatusOk,
        "serverinfo answers 200");
  check(xml_tag_text(body, "LocalIP", 0, text, sizeof(text), NULL), "LocalIP present");
  check(strcmp(text, kFixturePeerAddress) == 0, "LocalIP is the address the client reached");

  // An unknown local address falls back to the configured one rather than emitting
  // an empty or loopback address.
  make_server(server);
  check(format_launch_query(line, sizeof(line), "/launch", mode, kFixtureRiKey, kFixtureRiKeyId),
        "launch line formats again");
  check(server_parse_request_line(line, &request), "launch parses again");
  check(server_handle(server, &request, "", body, sizeof(body)) == kStatusOk,
        "launch answers 200 without a peer address");
  snprintf(expected, sizeof(expected), "rtspenc://%s:%d", kFixtureAddress, kFixtureRtspPort);
  check(xml_tag_text(body, "sessionUrl0", 0, text, sizeof(text), NULL), "session URL present");
  check(strcmp(text, expected) == 0, "an empty local address falls back to the configured one");
}

static void test_resume(server_t *server)
{
  make_server(server);
  char mode[32];
  snprintf(mode, sizeof(mode), "%dx%dx%d", kFixtureWidth, kFixtureHeight, kFixtureFps);
  char launch_line[kLineBytes];
  check(format_launch_query(launch_line, sizeof(launch_line), "/launch", mode, kFixtureRiKey,
                            kFixtureRiKeyId),
        "first launch line formats");
  server_request_t request;
  check(server_parse_request_line(launch_line, &request), "first launch parses");
  char body[kBodyBytes];
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == kStatusOk, "first launch succeeds");

  char first_session[64];
  check(xml_tag_text(body, "gamesession", 0, first_session, sizeof(first_session), NULL),
        "session id present");

  char resume_line[kLineBytes];
  check(format_launch_query(resume_line, sizeof(resume_line), "/resume", mode, kFixtureRiKey,
                            kFixtureRiKeyId),
        "resume line formats");
  check(server_parse_request_line(resume_line, &request), "resume parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == kStatusOk, "resume succeeds");
  check(server->resumes == 1, "resume is counted separately from launch");

  char second_session[64];
  check(xml_tag_text(body, "gamesession", 0, second_session, sizeof(second_session), NULL),
        "resume returns a session id");
  check(strcmp(first_session, second_session) == 0, "resume keeps the running session id");
}

static void test_rejections(server_t *server)
{
  make_server(server);
  char body[kBodyBytes];
  server_request_t request;
  char expected_id[64];
  snprintf(expected_id, sizeof(expected_id), "%d", kFixtureAppId);

  // Unknown app: an id that is one past the registered one, so the test cannot
  // accidentally borrow an id that some other fixture adds later.
  char query[kQueryBytes];
  snprintf(query, sizeof(query), "?appid=%d&mode=%dx%dx%d", kFixtureUnknownAppId, kFixtureWidth,
           kFixtureHeight, kFixtureFps);
  char line[kLineBytes];
  check(format_request(line, sizeof(line), "/launch", query), "unknown app line formats");
  check(server_parse_request_line(line, &request), "unknown app request parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == SERVER_STATUS_BAD_REQUEST,
        "an unknown app is rejected");
  check(server->state == SERVER_STATE_IDLE, "a rejected launch leaves the server idle");

  snprintf(query, sizeof(query), "?appid=%s&mode=nonsense", expected_id);
  check(format_request(line, sizeof(line), "/launch", query), "bad mode line formats");
  check(server_parse_request_line(line, &request), "bad mode request parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == SERVER_STATUS_BAD_REQUEST,
        "a malformed mode is rejected");

  char bad_key_mode[32];
  snprintf(bad_key_mode, sizeof(bad_key_mode), "%dx%dx%d", kFixtureWidth, kFixtureHeight,
           kFixtureFps);
  check(format_launch_query(line, sizeof(line), "/launch", bad_key_mode, kFixtureBadRiKey,
                            kFixtureRiKeyId),
        "bad rikey line formats");
  check(server_parse_request_line(line, &request), "bad rikey request parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == SERVER_STATUS_BAD_REQUEST,
        "a malformed rikey is rejected");
  check(server->rejected == 3, "every rejection is counted");

  check(server_parse_request_line("GET /nonsense HTTP/1.1", &request), "unknown path parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == SERVER_STATUS_NOT_FOUND,
        "an unknown endpoint answers 404");
  char text[16];
  check(xml_attribute(body, "status_code", text, sizeof(text)), "404 reply has status_code");
  check(strcmp(text, "404") == 0, "404 reply reports 404 to the client");

  check(!server_parse_request_line("nonsense", &request), "a malformed request line is refused");
  check(!server_parse_request_line("GET / HTTP/9.9", &request), "a bad protocol version is refused");
  check(!server_parse_request_line("PUT /x HTTP/1.1", &request), "an unsupported method is refused");
}

static void test_concurrent_session(server_t *server)
{
  make_server(server);
  server_add_app(server, kFixtureSecondAppId, kFixtureSecondAppTitle);
  char body[kBodyBytes];
  server_request_t request;
  char query[kQueryBytes];
  char line[kLineBytes];
  char mode[32];
  snprintf(mode, sizeof(mode), "%dx%dx%d", kFixtureWidth, kFixtureHeight, kFixtureFps);

  check(server_parse_request_line("GET /cancel HTTP/1.1", &request), "idle cancel parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == kStatusOk,
        "cancel on an idle server still succeeds");
  check(server->cancels == 0, "an idle cancel is not counted as a cancel");

  char launch_line[kLineBytes];
  check(format_launch_query(launch_line, sizeof(launch_line), "/launch", mode, kFixtureRiKey,
                            kFixtureRiKeyId),
        "first app launch line formats");
  check(server_parse_request_line(launch_line, &request), "launch parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == kStatusOk, "first app launches");

  snprintf(query, sizeof(query), "?appid=%d&mode=%s", kFixtureSecondAppId, mode);
  check(format_request(line, sizeof(line), "/launch", query), "second launch line formats");
  check(server_parse_request_line(line, &request), "second launch parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == SERVER_STATUS_BUSY,
        "a second app is refused while one runs");
  check(server->running_app_id == kFixtureAppId, "the running app is unchanged");

  check(server_parse_request_line("GET /cancel HTTP/1.1", &request), "cancel after launch parses");
  check(server_handle(server, &request, kFixtureAddress, body, sizeof(body)) == kStatusOk, "cancel answers 200");
  check(server->state == SERVER_STATE_IDLE, "cancel returns the server to idle");
  check(server->cancels == 1, "cancel is counted");
}

int main(void)
{
  server_t server;
  make_server(&server);

  test_server_info(&server);
  test_app_list(&server);
  test_launch_and_cancel(&server);
  test_advertised_address(&server);
  test_resume(&server);
  test_rejections(&server);
  test_concurrent_session(&server);

  if (g_failures == 0) {
    printf("server_core: ALL OK\n");
    return 0;
  }
  printf("server_core: %d failure(s)\n", g_failures);
  return 1;
}
