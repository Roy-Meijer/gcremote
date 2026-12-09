# Patches for libogc2

`lib/libogc2` is the unchanged upstream submodule. The CI build applies the patches here on top of it before it builds
and installs the library. Each patch names the libogc2 commit it was made for; when the submodule is updated, check each
one still applies (and is still needed), then do a console test.

- `libogc2-mq-close.patch`: a reset after a FIN could make lwIP post to a message box that `MQ_Close` was freeing
  (DSI exception in `tcp_input` on the console, 9 December 2026). To be offered upstream once tested.
