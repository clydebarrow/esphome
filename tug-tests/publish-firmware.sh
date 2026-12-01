#!/usr/bin/env bash
# Builds tug firmware and publishes it to the firmware store's beta channel, with flight-upload's
# scripts/publish-firmware.sh. Test sites offer it from Settings > Check for update at once; club sites once it is
# promoted to stable with scripts/promote-firmware.sh. A build already published is left as it is.
#
#   tug-tests/publish-firmware.sh                 builds and publishes tug-d1001, tug-jc1060, tug-wave7 and tug-wave8
#   tug-tests/publish-firmware.sh tug-d1001       just that one
#
# The D1001 and the Wave-8 in use have a LoRa relay, so tug-d1001 and tug-wave8 are built from tug-d1001-lora.yaml and
# tug-wave8-lora.yaml, which keep the device name.
#
# FLIGHT_UPLOAD is the flight-upload checkout (default ~/dev/opensourceprojects/flight-upload). The token and the
# options are that script's.
set -euo pipefail

publish="${FLIGHT_UPLOAD:-$HOME/dev/opensourceprojects/flight-upload}/scripts/publish-firmware.sh"
worktree="$(basename "$(cd "$(dirname "$0")/.." && pwd)")"

if [[ $# -eq 0 ]]; then
  set -- tug-d1001 tug-jc1060 tug-wave7 tug-wave8
fi

for name in "$@"; do
  name="$(basename "${name%.yaml}")"
  case "$name" in
    tug-d1001 | tug-wave8) config="tug-tests/$name-lora.yaml" ;;
    *) config="tug-tests/$name.yaml" ;;
  esac
  "$publish" "$worktree" "$config" "$name"
done
