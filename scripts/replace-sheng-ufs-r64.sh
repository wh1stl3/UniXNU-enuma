#!/bin/sh
set -eu
# Run from the resolved build tree, as in the existing board archive recipe.
: "${UNIXNU_DEVICE:?UNIXNU_DEVICE must name the device repository}"
provider=$(python3 "$UNIXNU_DEVICE/scripts/enuma_store_provider.py")
if [ "$provider" = stub ]; then
  python3 "$UNIXNU_DEVICE/scripts/check-enuma-ufs-store-symbols.py" \
    --archive build/ram-block/libRamBlock.a \
    --archive build/sheng-ufs/libShengUfs.a \
    --output build/sheng-ufs/store-provider-selection.json
  echo "stub store provider selected; skipping r64 replacement"
  exit 0
fi
python3 "$UNIXNU_DEVICE/scripts/enuma_store_provider.py" --check-ram
exec python3 "$UNIXNU_DEVICE/scripts/build-enuma-r64-observation.py" \
  --mode default --tree . --install-to build/sheng-ufs/libShengUfs.a
