#include "version.h"

// Supplied by the Makefile, from the release tag or from git describe.
#ifndef TERMINAL_RDP_VERSION
#define TERMINAL_RDP_VERSION "0.0.0-unknown"
#endif

static const char kId[] = TERMINAL_RDP_NAME " " TERMINAL_RDP_VERSION;

const char *terminal_rdp_version(void)
{
  return TERMINAL_RDP_VERSION;
}

const char *terminal_rdp_id(void)
{
  return kId;
}
