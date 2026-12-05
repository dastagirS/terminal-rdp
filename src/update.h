#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  char current[64];
  char latest[64];
  char tag[32];
  char asset_name[128];
  char asset_url[512];
  char sums_url[512];
  bool newer;
} update_info_t;

bool update_lookup_latest(update_info_t *info, char *error, size_t error_size);

bool update_install(const update_info_t *info, bool show_progress, char *error, size_t error_size);

int update_compare_versions(const char *left, const char *right);

bool update_asset_name_for_platform(const char *tag, char *out, size_t out_size);

bool update_extract_tag(const char *json, char *out, size_t out_size);

bool update_expected_digest(const char *sums, const char *asset_name, char *out, size_t out_size);
