#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
tmp="$(mktemp -d "${TMPDIR:-/tmp}/fsc-takeover.XXXXXX")"
trap 'rm -f "$tmp/takeover_tests"; rmdir "$tmp"' EXIT

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -pedantic -O2 \
    -I"$root/src" "$root/tests/fsc_throttle_takeover_test.cpp" -o "$tmp/takeover_tests"
"$tmp/takeover_tests"
