# Vendored protocol

`wlr-screencopy-unstable-v1.xml` is the wlroots screen-copy protocol that
Sunshine, grim and wf-recorder all speak, taken unchanged from
<https://gitlab.freedesktop.org/wlroots/wlroots/-/raw/master/protocol/wlr-screencopy-unstable-v1.xml>.

MIT licensed, Copyright 2018 Simon Ser, 2019 Andriy Yngvason. The license text is
inside the XML.

`wayland-scanner` turns it into C at build time, so the generated code never
enters the tree.
