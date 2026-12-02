#!/bin/sh
# Build ps2fix against the Moth repo (run from anywhere).  Rebuild whenever the
# repo moves: project chunks are versioned by struct layout.
set -e
D=$(cd "$(dirname "$0")" && pwd)
cd "$D/../.."
SEQ=$(ls seq/*.c seq/gen/*.c seq/harmony/*.c seq/mod/*.c | grep -v '^seq/out.c$' | tr '\n' ' ')
MODEL=$(ls model/*.c rt/*.c | tr '\n' ' ')
FX=$(ls fx/*.c fx/inserts/*.c | grep -v fx_bench | tr '\n' ' ')
gcc -std=c11 -O2 -ffp-contract=off -fsingle-precision-constant -w \
  -I. -Iengine -Ihost -Iseq -Iseq/gen -Iseq/harmony -Imodel -Irt -Ifx \
  -Iapps/composer/core -Iapps/composer/frame -Iapps/composer/pages \
  -Iapps/composer/control -Iapps/composer/patch \
  "$D/ps2fix.c" apps/composer/control/step_play.c engine/*.c engine/engines/*.c \
  $SEQ seq/out.c $MODEL $FX -lm -o "$D/ps2fix"
echo "built $D/ps2fix at $(git rev-parse --short HEAD)"
