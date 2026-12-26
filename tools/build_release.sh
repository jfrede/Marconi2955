#!/bin/sh
# Builds what a release on GitHub offers: build_release.sh OUTPUT_DIR [TAG]
#
# OUTPUT_DIR gets the firmware image and notes.md, the section of CHANGELOG.md for this version. With TAG, it has
# to be "v" and the version, so that a wrong tag makes no release. Needs PICO_SDK_PATH; PICO_TOOLCHAIN_PATH and
# picotool_DIR (environment) as the Pico SDK takes them. The workflow .github/workflows/release.yml runs this.
set -e
[ -n "$1" ] || { sed -n '2,6s/^# \{0,1\}//p' "$0"; exit 2; }
mkdir -p "$1"
output=$(cd "$1" && pwd)
cd "$(dirname "$0")/.."

version=$(sh fw/version.sh)
fail() { echo "build_release.sh: $1" >&2; exit 1; }
case $version in
    *+) fail "there are changes that are not committed" ;;
    *.*.*) ;;
    *) fail "the version needs the git history" ;;
esac
[ -z "$2" ] || [ "$2" = "v$version" ] || fail "the tag is $2, but this is version $version"
# GitHub keeps the line breaks of a release text, so each paragraph and list item goes on one line.
awk -v heading="## $version" '
    /^## / { on = $0 == heading; next }
    !on { next }
    /^$|^#|^- / { if (text != "") print text; text = ""; if ($0 == "") { if (started) print ""; next } }
    { sub(/^ +/, ""); text = text == "" ? $0 : text " " $0; started = 1 }
    END { if (text != "") print text }' CHANGELOG.md > "$output/notes.md"
[ -s "$output/notes.md" ] || fail "CHANGELOG.md has no section \"## $version\""

build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
cmake -S fw/target_rp2350 -B "$build" -DPICO_BOARD=marconi2955_cpu ${picotool_DIR:+-Dpicotool_DIR="$picotool_DIR"}
cmake --build "$build" --target marconi2955 -j "$(nproc)"
cp "$build/marconi2955.uf2" "$output/marconi2955_$version.uf2"
echo "Built $output/marconi2955_$version.uf2"
