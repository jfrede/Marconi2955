#!/bin/sh
# Writes the header with the version that HELP shows: version.sh HEADER
#
# 1.0.<number of commits>-<commit>, with a + when files were changed since. The number goes up with
# every commit. A build without git (Docker) takes it from FIRMWARE_VERSION in the environment.
# The header only changes with the version, so that nothing is compiled again without need.
base=1.0
cd "$(dirname "$0")" || exit 1
if [ -n "$FIRMWARE_VERSION" ]; then
    version=$FIRMWARE_VERSION
elif commit=$(git rev-parse --short=7 HEAD 2>/dev/null); then
    version=$base.$(git rev-list --count HEAD)-$commit
    [ -z "$(git status --porcelain --untracked-files=no 2>/dev/null)" ] || version=$version+
else
    version=$base
fi
# The character set of the instrument has capitals only.
line="#define FIRMWARE_VERSION \"$(printf %s "$version" | tr a-z A-Z)\""
[ "$(cat "$1" 2>/dev/null)" = "$line" ] || printf '%s\n' "$line" > "$1"
