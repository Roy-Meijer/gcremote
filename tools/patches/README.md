# Patches for libogc2 and libsmb2

`lib/libogc2` and `lib/libsmb2` are the unchanged upstream submodules. The CI build applies the patches here on top of
them before it builds and installs the libraries (libsmb2 over the copy in the toolchain image, which is the same
version), and `tests/build_smb_host.sh` applies the libsmb2 ones for the Linux test build. Each patch names the commit
it was made for; when a submodule is updated, check each one still applies (and is still needed), then do a console test.

- `libogc2-mq-close.patch`: a reset after a FIN could make lwIP post to a message box that `MQ_Close` was freeing
  (DSI exception in `tcp_input` on the console, 9 December 2026). To be offered upstream once tested.
- `libogc2-rcv-mss.patch` (libogc2 831e0ba): lwIP announces an MSS of 704 for incoming TCP and a window of 5 such
  segments. 704 bytes plus headers fit 3 pages of the network adapter's 4 KB receive memory, so 5 segments are in
  flight instead of 2 full size ones: uploads from a PC on Wi-Fi 15-20 % faster, the same on a wired PC (10 December
  2026, all transfers md5 checked). Sent segments keep the full size.
- `libsmb2-sessions.patch` (libsmb2 7f8698d): the server keeps up to four sessions on one connection, each with its
  own keys, selected by the SessionId of every request and reply. Windows opens one per logon session on the client
  (the user's, an elevated one, SYSTEM's), and before this each new one ended the one before, so its next request
  failed (10 December 2026). A failed logon no longer ends the session in use either. Session ids also start at a
  random value on every start instead of 0x1234: Windows still held the old ids and dropped the first connection after
  each console restart. To be offered upstream once tested.
