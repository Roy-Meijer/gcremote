#!/bin/sh
# The one place that decides the version of a build. Nothing in the sources holds a release number.
# usage: tools/version.sh version | hash | mark      (run from anywhere inside the repository)
#   version  the nearest tag (git describe --tags --abbrev=0) without the leading v, so the tag v1.0 gives 1.0.
#            No git or no tag (a zip of the sources): 0.0.0-unknown, which the updater counts as older than any release.
#   hash     the short commit, or "unknown"
#   mark     empty for a release build (HEAD is exactly the nearest tag and the tree is clean), "+" for every other build
cd "$(dirname "$0")/.." || exit 1
# only this repository counts: a zip of the sources unpacked inside another repository must not take that one's tags
[ "$(git rev-parse --show-toplevel 2>/dev/null)" = "$(pwd -P)" ] || export GIT_DIR=/nonexistent
tag=$(git describe --tags --abbrev=0 2>/dev/null)
case "${1:-}" in
version)
	if [ -n "$tag" ]; then printf '%s' "${tag#v}"; else printf '0.0.0-unknown'; fi ;;
hash)
	git rev-parse --short=7 HEAD 2>/dev/null || printf 'unknown' ;;
mark)
	head=$(git rev-parse HEAD 2>/dev/null)
	if [ -n "$tag" ] && [ -n "$head" ] && [ "$(git rev-parse "$tag^{commit}" 2>/dev/null)" = "$head" ] \
	   && [ -z "$(git status --porcelain 2>/dev/null)" ]; then :; else printf '+'; fi ;;
*)
	echo "usage: $0 version|hash|mark" >&2; exit 2 ;;
esac
