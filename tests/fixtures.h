#ifndef TERMINAL_RDP_TESTS_FIXTURES_H
#define TERMINAL_RDP_TESTS_FIXTURES_H

enum {

  kFixtureAppId = 881448767,
  kFixtureSecondAppId = 1,
  kFixtureHttpPort = 47989,
  kFixtureHttpsPort = 47984,
  kFixtureRtspPort = 48010,
  kFixtureWidth = 1280,
  kFixtureHeight = 720,
  kFixtureFps = 60,
  kFixtureCodecModeSupport = 3,
  kFixtureRiKeyId = 7,

  kFixtureUnknownAppId = 4242,
};

static const char kFixtureHostname[] = "test-host";
static const char kFixtureVersion[] = "0.0.0-test";

static const char kFixtureAddress[] = "192.0.2.10";

static const char kFixturePeerAddress[] = "198.51.100.7";
static const char kFixtureAppTitle[] = "Desktop";
static const char kFixtureSecondAppTitle[] = "Second";
static const char kFixtureRiKey[] = "00112233445566778899aabbccddeeff";

static const char kFixtureBadRiKey[] = "not-hex";

#endif
