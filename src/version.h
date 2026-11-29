// The version this binary reports.
//
// The Makefile supplies TERMINAL_RDP_VERSION from the release tag, or from
// `git describe` for a local build, so a binary never claims to be a release it is
// not. If the version cannot be determined the build reports 0.0.0-unknown.

#ifndef TERMINAL_RDP_VERSION_H
#define TERMINAL_RDP_VERSION_H

#define TERMINAL_RDP_NAME "terminal-rdp"

// The bare version, for example "0.1.0".
const char *terminal_rdp_version(void);

// "terminal-rdp <version>", which is what /serverinfo carries and --version prints.
const char *terminal_rdp_id(void);

#endif
