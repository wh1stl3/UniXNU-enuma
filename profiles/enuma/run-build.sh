#!/usr/bin/env bash
set -u

if [ "$#" -lt 2 ]; then
    printf 'usage: %s <new-output-directory> <command> [args...]\n' "$0" >&2
    exit 2
fi

output=$1
shift
mkdir -- "$output" || exit 1
cd -- "$output" || exit 1
printf '%s\n' "$$" > launcher.pid || exit 1

set +e
"$@" > build.log 2>&1
rc=$?
printf '%s\n' "$rc" > exit-code || exit 1
exit "$rc"
