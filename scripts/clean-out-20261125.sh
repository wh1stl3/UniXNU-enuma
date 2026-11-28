#!/usr/bin/env bash
set -euo pipefail

OUT=/mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/out
[[ "${OUT}" == /mnt/d/Code/PortingiOS/enuma/UniXNU-enuma/out ]] || { echo "Unsafe OUT path" >&2; exit 2; }
[[ -d "$OUT" ]] || { echo "OUT directory not found: $OUT" >&2; exit 2; }

mode=${1:-}
if [[ $# -gt 1 || ( -n "$mode" && "$mode" != --apply ) ]]; then
  echo "Usage: bash clean-out-20261125.sh [--apply]" >&2
  exit 2
fi

keep=(
  userdata-clean-20261112
  data-seed-macos-20261119
  r56-dyld-cache-20261123
  ufs-sm8250-seedfix-20261124-r66
  ownerdata-20261125
  ufs-sm8250-ipc2-20261124-r67
)
is_kept() {
  local n=$1 k
  for k in "${keep[@]}"; do [[ "$n" == "$k" ]] && return 0; done
  return 1
}

candidates=()
kept_count=0
while IFS= read -r -d '' path; do
  name=${path##*/}
  # Only direct child directory basenames are ever eligible.
  [[ "$path" == "$OUT/$name" && "$name" != *..* && "$name" != */* ]] || { echo "Unsafe candidate: $path" >&2; exit 2; }
  if is_kept "$name"; then
    ((kept_count+=1))
  else
    candidates+=("$name")
  fi
done < <(find "$OUT" -mindepth 1 -maxdepth 1 -type d -print0)

size_of() {
  du -sh -- "$OUT/$1" | awk 'NR==1 {print $1}'
}
total=0
if ((${#candidates[@]})); then
  total=$(du -sch -- "${candidates[@]/#/$OUT/}" | tail -n 1 | awk '{print $1}')
fi

printf 'Directories to delete: %d\n' "${#candidates[@]}"
printf 'Total size: %s\n' "${total:-0}"
printf 'Retained listed directories: %d\n' "$kept_count"
for name in "${candidates[@]}"; do
  printf '%s  %s\n' "$(size_of "$name")" "$name"
done

if [[ "$mode" == --apply ]]; then
  echo "Deleting candidates (total above):"
  for name in "${candidates[@]}"; do
    path="$OUT/$name"
    [[ "$path" == "$OUT/"* && "$name" != *..* && "$name" != */* && -d "$path" ]] || { echo "Unsafe path, stopping: $path" >&2; exit 2; }
    freed=$(size_of "$name")
    rm -rf -- "$OUT/$name"
    printf 'Freed %s  %s\n' "$freed" "$name"
  done
fi
