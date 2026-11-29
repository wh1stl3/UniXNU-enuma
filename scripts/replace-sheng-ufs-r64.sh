#!/bin/sh
set -eu
# Run from the resolved build tree, as in the existing board archive recipe.
: "${UNIXNU_DEVICE:?UNIXNU_DEVICE must name the device repository}"
exec python3 "$UNIXNU_DEVICE/scripts/rebuild-sheng-ufs-r64.py" \
  --device "$UNIXNU_DEVICE" --output build/sheng-ufs/libShengUfs.a
