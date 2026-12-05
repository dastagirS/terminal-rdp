#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "progress.h"
#include "update.h"

enum { kLineMax = 320, kDigestBuffer = 65 };

static int failures = 0;

static void expect(bool condition, const char *message) {
  if (!condition) {
    printf("FAIL: %s\n", message);
    failures++;
  }
}

static void expect_compare(const char *left, const char *right, int expected) {
  int actual = update_compare_versions(left, right);
  if (actual != expected) {
    printf("FAIL: compare %s with %s: expected %d, got %d\n", left, right, expected, actual);
    failures++;
  }
}

static void expect_tag(const char *json, const char *expected) {
  char tag[32];
  bool found = update_extract_tag(json, tag, sizeof tag);
  if (expected == NULL) {
    expect(!found, "a body without a tag should not yield one");
    return;
  }
  if (!found) {
    printf("FAIL: expected tag %s, found none\n", expected);
    failures++;
    return;
  }
  if (strcmp(tag, expected) != 0) {
    printf("FAIL: expected tag %s, got %s\n", expected, tag);
    failures++;
  }
}

static void test_version_order(void) {
  expect_compare("0.2.3", "0.2.4", -1);
  expect_compare("0.2.4", "0.2.3", 1);
  expect_compare("0.2.3", "0.2.3", 0);
  expect_compare("v0.2.3", "0.2.4", -1);
  expect_compare("0.2.10", "0.2.9", 1);
  expect_compare("0.3", "0.2.9", 1);
  expect_compare("1.0.0", "0.9.9", 1);
  expect_compare("0.2.3-5-gabc123", "0.2.3", 0);
  expect_compare("0.2.3-dirty", "0.2.3", 0);
  expect_compare("0.2.3", "0.2.3-1-gabc", 0);
}

static void test_tag_extraction(void) {
  expect_tag("{\"url\": \"x\", \"tag_name\": \"v0.2.4\", \"name\": \"y\"}", "v0.2.4");
  expect_tag("{\"tag_name\":\"v1.0.0\"}", "v1.0.0");
  expect_tag("{\"message\": \"Not Found\"}", NULL);
  expect_tag("{\"tag_name\": \"\"}", NULL);
}

static void test_asset_name(void) {
  char name[128];
  bool built = update_asset_name_for_platform("v0.2.3", name, sizeof name);
  if (!built) {
    return;
  }
  expect(strncmp(name, "terminal-rdp-v0.2.3-", 20) == 0, "asset name should carry the tag");
  expect(strstr(name, ".tar.gz") != NULL, "asset name should be a tarball");
}

static void test_digest_selection(void) {
  const char *sums =
      "ed05476c88fae3e7fe450b10584f98c49067ceacda39dff1d62edb936620c0b8  "
      "./terminal-rdp-v0.2.3-linux-x86_64.tar.gz\n"
      "ddd04b6f764bc59db2a14c7f1b0ce56f0ca82031bbf27b6a70b1713cb2e40ec8  "
      "./terminal-rdp-v0.2.3-macos-arm64.tar.gz\n";
  char digest[kDigestBuffer];

  bool found = update_expected_digest(sums, "terminal-rdp-v0.2.3-macos-arm64.tar.gz", digest,
                                      sizeof digest);
  expect(found, "the macos line is found in a two line sums file");
  if (found) {
    expect(strcmp(digest, "ddd04b6f764bc59db2a14c7f1b0ce56f0ca82031bbf27b6a70b1713cb2e40ec8") == 0,
           "the macos digest is not confused with the linux one");
  }

  found = update_expected_digest(sums, "terminal-rdp-v0.2.3-linux-x86_64.tar.gz", digest,
                                 sizeof digest);
  expect(found, "the linux line is found");
  if (found) {
    expect(strcmp(digest, "ed05476c88fae3e7fe450b10584f98c49067ceacda39dff1d62edb936620c0b8") == 0,
           "the linux digest is the linux one");
  }

  expect(!update_expected_digest(sums, "terminal-rdp-v9.9.9-macos-arm64.tar.gz", digest,
                                 sizeof digest),
         "a name that is not listed yields nothing");
  expect(!update_expected_digest("not a sums file at all", "terminal-rdp-x.tar.gz", digest,
                                 sizeof digest),
         "a body without digests yields nothing");
  expect(!update_expected_digest("", "terminal-rdp-x.tar.gz", digest, sizeof digest),
         "an empty body yields nothing");

  const char *carriage_returns =
      "ddd04b6f764bc59db2a14c7f1b0ce56f0ca82031bbf27b6a70b1713cb2e40ec8  "
      "./terminal-rdp-v0.2.3-macos-arm64.tar.gz\r\n";
  expect(update_expected_digest(carriage_returns, "terminal-rdp-v0.2.3-macos-arm64.tar.gz", digest,
                                sizeof digest),
         "a line ending in carriage return still matches");
}

static void test_progress_rendering(void) {
  char line[kLineMax];

  progress_state_t start;
  memset(&start, 0, sizeof start);
  start.transferred = 0;
  start.total = 1000;
  start.elapsed_ms = 500;
  start.width = 40;
  progress_render(&start, line, sizeof line);
  expect(strstr(line, "  0%") != NULL, "an empty download renders as 0 percent");

  progress_state_t half;
  memset(&half, 0, sizeof half);
  half.transferred = 500;
  half.total = 1000;
  half.elapsed_ms = 1000;
  half.width = 40;
  progress_render(&half, line, sizeof line);
  expect(strstr(line, " 50%") != NULL, "half a download renders as 50 percent");
  expect(strstr(line, "500 B/1000 B") != NULL, "the byte counts are shown");
  expect(strstr(line, "eta") != NULL, "the remaining time is shown");

  progress_state_t unknown;
  memset(&unknown, 0, sizeof unknown);
  unknown.transferred = 2048;
  unknown.total = 0;
  unknown.elapsed_ms = 1000;
  unknown.width = 40;
  progress_render(&unknown, line, sizeof line);
  expect(strstr(line, "2.0 KiB") != NULL, "an unknown length still shows progress");
  expect(strstr(line, "%") != NULL, "an unknown length still shows a percentage");

  progress_state_t done;
  memset(&done, 0, sizeof done);
  done.transferred = 1000;
  done.total = 1000;
  done.elapsed_ms = 1000;
  done.width = 40;
  progress_render(&done, line, sizeof line);
  expect(strstr(line, "100%") != NULL, "a finished download renders as 100 percent");
  expect(strstr(line, "eta") == NULL, "a finished download has no remaining time");
}

static int count_glyph(const char *text, const char *glyph) {
  int count = 0;
  size_t glyph_length = strlen(glyph);
  const char *cursor = text;
  while ((cursor = strstr(cursor, glyph)) != NULL) {
    count++;
    cursor += glyph_length;
  }
  return count;
}

static void test_bar_length(void) {
  char line[kLineMax];
  progress_state_t state;
  memset(&state, 0, sizeof state);
  state.transferred = 1000;
  state.total = 1000;
  state.elapsed_ms = 1000;
  state.width = 40;
  progress_render(&state, line, sizeof line);
  expect(count_glyph(line, "\xe2\x96\x88") == 20, "a forty column bar draws twenty full cells");
  expect(count_glyph(line, "\xe2\x96\x91") == 0, "a finished bar has no empty cells");

  memset(&state, 0, sizeof state);
  state.transferred = 0;
  state.total = 1000;
  state.elapsed_ms = 1000;
  state.width = 40;
  progress_render(&state, line, sizeof line);
  expect(count_glyph(line, "\xe2\x96\x91") == 20, "an empty bar draws twenty empty cells");
  expect(count_glyph(line, "\xe2\x96\x88") == 0, "an empty bar has no full cells");

  memset(&state, 0, sizeof state);
  state.transferred = 500;
  state.total = 1000;
  state.elapsed_ms = 1000;
  state.width = 40;
  progress_render(&state, line, sizeof line);
  expect(count_glyph(line, "\xe2\x96\x88") + count_glyph(line, "\xe2\x96\x91") == 20,
         "half a download still draws twenty cells");
}

static void test_human_bytes(void) {
  char text[48];
  progress_human_bytes(512, text, sizeof text);
  expect(strcmp(text, "512 B") == 0, "small sizes stay in bytes");
  progress_human_bytes(1536, text, sizeof text);
  expect(strcmp(text, "1.5 KiB") == 0, "sizes move to kibibytes");
  progress_human_bytes(5 * 1024 * 1024, text, sizeof text);
  expect(strcmp(text, "5.0 MiB") == 0, "sizes move to mebibytes");
}

int main(void) {
  test_version_order();
  test_tag_extraction();
  test_asset_name();
  test_digest_selection();
  test_progress_rendering();
  test_bar_length();
  test_human_bytes();
  if (failures != 0) {
    printf("update: %d failure(s)\n", failures);
    return 1;
  }
  printf("update: ALL OK\n");
  return 0;
}
