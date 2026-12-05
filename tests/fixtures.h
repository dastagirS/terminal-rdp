// Shared fixture values for the protocol tests.
//
// Everything here is synthetic. No test may carry a real hostname, address,
// machine name, build number or key: a test that needs a value that varies per
// machine has to derive it, and anything else belongs here once, named, so a
// reader can tell a fixture from a fact about the world.

#ifndef TERMINAL_RDP_TESTS_FIXTURES_H
#define TERMINAL_RDP_TESTS_FIXTURES_H

enum {
  // Sunshine's published Desktop app id. It is part of the protocol, not a value
  // taken from any machine.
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
  // An id no fixture registers, for the rejection paths.
  kFixtureUnknownAppId = 4242,
};

static const char kFixtureHostname[] = "test-host";
static const char kFixtureVersion[] = "0.0.0-test";
// The RFC 5737 documentation ranges, so neither value can be a real host.
static const char kFixtureAddress[] = "192.0.2.10";
// The address a client supposedly reached us on, distinct from the configured one.
static const char kFixturePeerAddress[] = "198.51.100.7";
static const char kFixtureAppTitle[] = "Desktop";
static const char kFixtureSecondAppTitle[] = "Second";
static const char kFixtureRiKey[] = "00112233445566778899aabbccddeeff";
// Not hex, so the server must refuse it rather than half-decode it.
static const char kFixtureBadRiKey[] = "not-hex";

#endif
