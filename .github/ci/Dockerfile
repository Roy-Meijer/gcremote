# The GameCube build environment, pinned: libogc2's image of 30 November 2026 (devkitPPC r51, gcc 16.2.0, libdvm,
# libsmb2 7.0.0, zlib-ng 2.3.3; tools/ci-versions.txt is checked against it) and devkitARM r68 for the program sent
# to the GBA. libogc2 itself is built at the commit of the lib/libogc2 submodule. Updating = new digests here, then a console test.
FROM ghcr.io/extremscorner/libogc2@sha256:3582eff31252fec4a6c9ace596acb2ea5c1d57f6311c6df301dd105ac61683f5
COPY --from=devkitpro/devkitarm@sha256:116afba8df8453961de2936ffab20dd441edf4d682856c1ec8b0e53d7ed0bbf5 /opt/devkitpro/devkitARM /opt/devkitpro/devkitARM
