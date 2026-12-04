#!/usr/bin/env bash
# handmouse.py in the venv of its provider (--ep, default migraphx; hands.py says how each venv was made).
#   tools/linux/hands/handmouse.sh                 # the iGPU (MIGraphX), until Ctrl+C
#   tools/linux/hands/handmouse.sh --dry-run --seconds 30
#   tools/linux/hands/handmouse.sh --ep vitisai      # the NPU (Ryzen AI, ryzenai.sh)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ep=migraphx prev=
for a in "$@"; do
  [[ $prev == --ep ]] && ep=$a
  prev=$a
done
case $ep in
  migraphx) export LD_LIBRARY_PATH=/tmp/migraphx-pkg/root/opt/rocm/lib:/tmp/migraphx-pkg/root/opt/rocm/lib/migraphx/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
            py=/tmp/ort-migraphx/bin/python ;;
  webgpu)   py=/tmp/ort-webgpu/bin/python ;;
  cpu)      py=/tmp/fah-venv/bin/python ;;
  vitisai)  exec "$HERE/ryzenai.sh" python "$HERE/handmouse.py" --ep "$ep" "$@" ;;  # the NPU
  *)        echo "unknown --ep $ep" >&2; exit 2 ;;
esac
exec "$py" "$HERE/handmouse.py" --ep "$ep" "$@"
