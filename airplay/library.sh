#!/bin/sh
# Get the AirPlay library, with our change (shairplay-relay.patch: the Home app's display and controls), into ../shairplay,
# where Cargo.toml expects it. Does nothing when it is there already.
set -e
cd "$(dirname "$0")"
REV=675f0c5e0482a4441e0ee23e5e50f0fc3333d96d
patch=$PWD/shairplay-relay.patch
now="$REV $(sha256sum < "$patch")"
[ "$(cat ../shairplay/.git/built-from 2>/dev/null)" = "$now" ] && exit 0
[ -d ../shairplay ] || git clone -q https://github.com/pawlowskialex/shairplay-rust ../shairplay
cd ../shairplay
git checkout -q -f "$REV"
git clean -fdq
git apply "$patch"
echo "$now" > .git/built-from
