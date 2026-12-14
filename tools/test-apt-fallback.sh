#!/usr/bin/env bash
# Run on the Ubuntu release runner after restoring the mirror and updating
# the indexes. Keep this out of normal checks so a warm build doesn't need
# another network download. Neither package is installed.
set -euo pipefail

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cd "$dir"
LC_ALL=C apt-get download gdebi-core hello | tee apt.log
grep -E '^Get:[0-9]+ file:/tmp/ubuntu-mirror/?.* gdebi-core ' apt.log
grep -E '^Get:[0-9]+ https?://.* hello ' apt.log
