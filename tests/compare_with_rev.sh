#!/bin/sh
# Compares the modern simulation in the working tree against a git revision.
#
#   sh tests/compare_with_rev.sh REV            within tolerance (a change to rounding only)
#   sh tests/compare_with_rev.sh REV --exact    byte for byte (a pure refactor)
#
# Builds tests/modern_sim_compare.cpp twice, against REV's src/ and against the working
# tree's, streams the reference's frames into the working tree's build through a pipe
# (nothing large touches the disk), and prints one line per preset. Exit status 0 = pass.
# REV must have src/FlurryModernSimulation.h, which first appears in f86e38d6.
set -eu

rev=${1:?usage: sh tests/compare_with_rev.sh REV [--exact]}
mode=${2:-}
root=$(git rev-parse --show-toplevel)
# Stop at a bad revision. Without this, git archive fails inside the pipe below, tar
# reports success on its empty input, and the script fails later with a misleading
# "FlurryModernSimulation.h not found" from the compiler.
if ! git -C "$root" rev-parse --verify --quiet "$rev^{commit}" >/dev/null; then
    echo "compare_with_rev.sh: $rev is not a commit in this repository" >&2
    exit 2
fi
tmp=$(mktemp -d /tmp/mf_compare.XXXXXX)
trap 'rm -rf "$tmp"' EXIT

git -C "$root" archive "$rev" src | tar -x -C "$tmp"
flags="-std=c++17 -O2 -Wall -Wextra"
c++ $flags -I"$tmp/src"  "$root/tests/modern_sim_compare.cpp" -o "$tmp/reference"
c++ $flags -I"$root/src" "$root/tests/modern_sim_compare.cpp" -o "$tmp/working"

echo "reference: $(git -C "$root" rev-parse --short "$rev")   working tree: $(git -C "$root" rev-parse --short HEAD) plus uncommitted changes"
"$tmp/reference" trace | "$tmp/working" compare $mode
