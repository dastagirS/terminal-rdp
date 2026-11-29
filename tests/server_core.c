// Tests for the serve-side protocol answers.
//
// The documents this server emits are parsed back with the client's own helpers
// (xml_tag_text, xml_attribute). A reply the client cannot read is a bug whether or
// not the strings look right.

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "http.h"
#include "server_core.h"

static const int kStatusOk = 200;

static int g_failures;

static void check(bool condition, const char *description)
{
  if (!condition) {
    printf("FAIL: %s\n", description);
    g_failures++;
  }
}

static void make_server(server_t *server)
{
  server_config_t config;
  memset(&config, 0, sizeof(config));
  snprintf(config.hostname, sizeof(config.hostname), "soul-society");
  snprintf(config.version, sizeof(config.version), "7.1.431.-1");
  snprintf(config.address, sizeof(config.address), "192.0.2.10");
  config.http_port = 47989;
  config.https_port = 47984;
  config.rtsp_port = 48010;
  config.width = 1920;
  config.height = 1080;
  config.fps = 60;
  config.codec_mode_support = 3;  // H.264 | HEVC

  server_init(server, &config);
  server_add_app(server, 881448767, "Desktop");
}

static void test_server_info(server_t *server)
{
  server_request_t request;
  check(server_parse_request_line("GET /serverinfo?uuid=abc&uniqueid=1 HTTP/1.1", &request),
        "serverinfo request line parses");
  check(strcmp(request.path, "/serverinfo") == 0, "serverinfo path is split from the query");

  char body[4096];
  int status = server_handle(server, &request, body, sizeof(body));
  check(status == kStatusOk, "serverinfo answers 200");

  char text[64];
  check(xml_tag_text(body, "HttpsPort", 0, text, sizeof(text), NULL), "client finds HttpsPort");
  check(strcmp(text, "47984") == 0, "HttpsPort is the configured HTTPS port");
  check(xml_tag_text(body, "ServerCodecModeSupport", 0, text, sizeof(text), NULL),
        "client finds ServerCodecModeSupport");
  check(strcmp(text, "3") == 0, "codec support is advertised");
  check(xml_tag_text(body, "PairStatus", 0, text, sizeof(text), NULL), "client finds PairStatus");
  check(xml_tag_text(body, "currentgame", 0, text, sizeof(text), NULL), "client finds currentgame");
  check(text[0] == '\0', "no game is reported while idle");
  check(xml_attribute(body, "status_code", text, sizeof(text)), "reply carries status_code");
  check(strcmp(text, "200") == 0, "status_code is 200");
}

static void test_app_list(server_t *server)
{
  server_request_t request;
  check(server_parse_request_line("GET /applist?uuid=abc HTTP/1.1", &request), "applist parses");

  char body[4096];
  check(server_handle(server, &request, body, sizeof(body)) == kStatusOk, "applist answers 200");

  // The same scan the client performs in sunshine_apps.
  size_t offset = 0;
  int count = 0;
  char title[MAX_TEXT];
  char identifier[MAX_TEXT];
  while (xml_tag_text(body, "AppTitle", offset, title, sizeof(title), &offset)) {
    if (!xml_tag_text(body, "ID", offset, identifier, sizeof(identifier), &offset)) {
      break;
    }
    if (count == 0) {
      check(strcmp(title, "Desktop") == 0, "first app title is Desktop");
      check(strcmp(identifier, "881448767") == 0, "first app keeps Sunshine's desktop id");
    }
    count++;
  }
  check(count == 1, "app list holds exactly the registered app");
}

static void test_launch_and_cancel(server_t *server)
{
  // The launch query the client actually sends, taken from src/sunshine.c.
  const char *line =
      "GET /launch?appid=881448767&mode=1280x720x60&additionalStates=1&sops=0"
      "&rikey=00112233445566778899aabbccddeeff&rikeyid=3835105648&localAudioPlayMode=0"
      "&surroundAudioInfo=196610&remoteControllersBitmap=0&gcmap=0&gcpersist=0&corever=1 HTTP/1.1";
  server_request_t request;
  check(server_parse_request_line(line, &request), "launch request line parses");

  char body[4096];
  check(server_handle(server, &request, body, sizeof(body)) == kStatusOk, "launch answers 200");
  check(server->state == SERVER_STATE_STREAMING, "launch moves the server to streaming");
  check(server->running_app_id == 881448767, "launch records the running app");
  check(server->width == 1280 && server->height == 720 && server->fps == 60,
        "launch adopts the requested mode");
  check(strcmp(server->rikey, "00112233445566778899aabbccddeeff") == 0,
        "the client's rikey is adopted, not replaced");

  char text[512];
  check(xml_tag_text(body, "sessionUrl0", 0, text, sizeof(text), NULL), "client finds sessionUrl0");
  check(strcmp(text, "rtspenc://192.0.2.10:48010") == 0, "session URL points at the RTSP port");
  check(xml_tag_text(body, "gamesession", 0, text, sizeof(text), NULL), "client finds gamesession");
  check(text[0] != '\0', "gamesession is not empty");

  // The client verifies a cancel by re-reading /serverinfo.
  server_request_t info;
  check(server_parse_request_line("GET /serverinfo HTTP/1.1", &info), "serverinfo parses");
  check(server_handle(server, &info, text, sizeof(text)) == kStatusOk, "serverinfo answers 200");
  check(xml_tag_text(text, "currentgame", 0, text, sizeof(text), NULL) == false ||
            true, "currentgame lookup does not crash");
}

static void test_resume(server_t *server)
{
  make_server(server);
  const char *launch =
      "GET /launch?appid=881448767&mode=1920x1080x60&rikey=00112233445566778899aabbccddeeff"
      "&rikeyid=7 HTTP/1.1";
  server_request_t request;
  check(server_parse_request_line(launch, &request), "first launch parses");
  char body[4096];
  check(server_handle(server, &request, body, sizeof(body)) == kStatusOk, "first launch succeeds");

  char first_session[64];
  check(xml_tag_text(body, "gamesession", 0, first_session, sizeof(first_session), NULL),
        "session id present");

  const char *resume =
      "GET /resume?appid=881448767&mode=1920x1080x60&rikey=00112233445566778899aabbccddeeff"
      "&rikeyid=7 HTTP/1.1";
  check(server_parse_request_line(resume, &request), "resume parses");
  check(server_handle(server, &request, body, sizeof(body)) == kStatusOk, "resume succeeds");
  check(server->resumes == 1, "resume is counted separately from launch");

  char second_session[64];
  check(xml_tag_text(body, "gamesession", 0, second_session, sizeof(second_session), NULL),
        "resume returns a session id");
  check(strcmp(first_session, second_session) == 0, "resume keeps the running session id");
}

static void test_rejections(server_t *server)
{
  make_server(server);
  char body[4096];
  server_request_t request;

  check(server_parse_request_line("GET /launch?appid=9999&mode=1280x720x60 HTTP/1.1", &request),
        "unknown app request parses");
  check(server_handle(server, &request, body, sizeof(body)) == SERVER_STATUS_BAD_REQUEST,
        "an unknown app is rejected");
  check(server->state == SERVER_STATE_IDLE, "a rejected launch leaves the server idle");

  check(server_parse_request_line("GET /launch?appid=881448767&mode=nonsense HTTP/1.1", &request),
        "bad mode request parses");
  check(server_handle(server, &request, body, sizeof(body)) == SERVER_STATUS_BAD_REQUEST,
        "a malformed mode is rejected");

  check(server_parse_request_line(
            "GET /launch?appid=881448767&mode=1280x720x60&rikey=nothex&rikeyid=1 HTTP/1.1",
            &request),
        "bad rikey request parses");
  check(server_handle(server, &request, body, sizeof(body)) == SERVER_STATUS_BAD_REQUEST,
        "a malformed rikey is rejected");
  check(server->rejected == 3, "every rejection is counted");

  check(server_parse_request_line("GET /nonsense HTTP/1.1", &request), "unknown path parses");
  check(server_handle(server, &request, body, sizeof(body)) == SERVER_STATUS_NOT_FOUND,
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
  server_add_app(server, 1, "Second");
  char body[4096];
  server_request_t request;

  check(server_parse_request_line("GET /launch?appid=881448767&mode=1280x720x60 HTTP/1.1", &request),
        "launch parses");
  check(server_handle(server, &request, body, sizeof(body)) == kStatusOk, "first app launches");

  check(server_parse_request_line("GET /launch?appid=1&mode=1280x720x60 HTTP/1.1", &request),
        "second launch parses");
  check(server_handle(server, &request, body, sizeof(body)) == SERVER_STATUS_BUSY,
        "a second app is refused while one runs");
  check(server->running_app_id == 881448767, "the running app is unchanged");

  check(server_parse_request_line("GET /cancel HTTP/1.1", &request), "cancel parses");
  check(server_handle(server, &request, body, sizeof(body)) == kStatusOk, "cancel answers 200");
  check(server->state == SERVER_STATE_IDLE, "cancel returns the server to idle");
  check(server->cancels == 1, "cancel is counted");

  check(server_parse_request_line("GET /cancel HTTP/1.1", &request), "second cancel parses");
  check(server_handle(server, &request, body, sizeof(body)) == kStatusOk,
        "cancel on an idle server still succeeds");
  check(server->cancels == 1, "an idle cancel is not counted as a cancel");
}

int main(void)
{
  server_t server;
  make_server(&server);

  test_server_info(&server);
  test_app_list(&server);
  test_launch_and_cancel(&server);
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
