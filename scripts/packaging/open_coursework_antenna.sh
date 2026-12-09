#!/usr/bin/env bash
# Open the independent antenna workbench from the Linux coursework checkout.
set -euo pipefail
checkout=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
executable="$checkout/build/coursework-gui/fea/fea"
work="$checkout/artifacts/coursework-antenna-live-20261208/desktop"
if [[ ! -x "$executable" ]]; then
    echo "Build the GUI with cmake --build build/coursework-gui --target fea" >&2
    exit 1
fi
mkdir -p -- "$work"/{profile,config,cache,state,data,tmp,jobs}
export RANGE_APPLICATION_PROFILE_DIR="$work/profile" RANGE_ANTENNA_RUN_DIR="$work/jobs"
export XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache"
export XDG_DATA_HOME="$work/data" XDG_STATE_HOME="$work/state" TMPDIR="$work/tmp"
export OPENBLAS_NUM_THREADS=1 OMP_NUM_THREADS=1
cd -- "$work"
exec "$executable" --control "$checkout/src/fea/examples/antenna-control/antenna-ringdown.rcontrol"
