#!/bin/sh
# Brings the update page on a web server up to date: update-site.sh BASE_DIR
#
# Fetches the main branch and the released images from GitHub and puts the page together in a new folder. Only when
# that worked and something changed, BASE_DIR/current points to it, so visitors never see half a page.
set -eu
base=$1
repository=https://github.com/jfrede/Marconi2955
umask 022
cd "$base"

if [ -d source/.git ]; then
    git -C source fetch -q --depth 1 origin main
    git -C source reset -q --hard FETCH_HEAD
else
    git clone -q --depth 1 --branch main "$repository" source
fi

new=site-$(date +%Y%m%d-%H%M%S)
trap 'rm -rf "$new"' EXIT
python3 source/tools/build_update_site.py "$new"
if [ -e current ] && diff -rq "$new" current/ > /dev/null; then
    echo "No change"
    exit
fi
ln -s "$new" current.new
mv -T current.new current
trap - EXIT
for old in site-*; do
    [ "$old" = "$new" ] || rm -rf "$old"
done
echo "Published $new"
