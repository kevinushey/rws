#!/bin/sh
# Run the Rust tests under R so the embedding test actually starts R.
# Cargo also builds the library from the packaged sources without R.
set -eu

usage() {
  cat <<'EOF'
Usage: tools/publish-rws-sys.sh [--dry-run | --publish]

  --dry-run   Test rws-sys, list the package files and verify the crate (default).
  --publish   Run the same checks, then upload to crates.io.

Commit the release changes first. For a manual upload, run cargo login
with a crates.io token that can publish this crate. For the first release
the token needs the publish-new permission.
EOF
}

if [ "$#" -gt 1 ]; then
  usage >&2
  exit 2
fi

mode=${1:---dry-run}
case "$mode" in
  --dry-run|--publish) ;;
  -h|--help) usage; exit 0 ;;
  *) usage >&2; exit 2 ;;
esac

CDPATH='' cd "$(dirname "$0")/.."
R CMD cargo test --package rws-sys
cargo package --package rws-sys --list
cargo publish --package rws-sys --registry crates-io --locked --dry-run

if [ "$mode" = --dry-run ]; then
  echo "Dry run complete. Use --publish to upload to crates.io."
  exit 0
fi

commit=$(git rev-parse HEAD)
package=$(cargo pkgid --package rws-sys)
version=${package##*[@#]}
tag=rws-sys-v$version

cargo publish --package rws-sys --registry crates-io --locked

# Leave tagging to the maintainer. Pushing a release tag starts the workflow.
echo "To tag the published commit, run"
echo "  git tag -a $tag -m 'rws-sys $version' $commit"
echo "  git push origin $tag"
