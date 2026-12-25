#!/bin/sh
# Writes the header with the version that HELP shows: version.sh HEADER. Without HEADER it prints the version.
#
# 1.1.<number of commits since 1.0>, with a + when files were changed since the last one. A build without git (Docker) takes it from FIRMWARE_VERSION in the environment.
# The header only changes with the version, so that nothing is compiled again without need.
base=1.1
before=133 # commits up to the last 1.0
cd "$(dirname "$0")" || exit 1
if [ -n "$FIRMWARE_VERSION" ]; then
    version=$FIRMWARE_VERSION
elif count=$(git rev-list --count HEAD 2>/dev/null); then
    version=$base.$((count - before))
    [ -z "$(git status --porcelain --untracked-files=no 2>/dev/null)" ] || version=$version+
else
    version=$base
fi
[ -n "$1" ] || { echo "$version"; exit; }
line="#define FIRMWARE_VERSION \"$version\""
[ "$(cat "$1" 2>/dev/null)" = "$line" ] || printf '%s\n' "$line" > "$1"
