#!/usr/bin/env bash
# Runs a command in AMD's Ryzen AI environment (the NPU's VitisAI EP), as installed by its install_ryzen_ai.sh into
# external/ryzen-ai/venv (Ryzen AI 1.9 for Linux, made for Ubuntu 24.04; Python 3.12):
#   tools/linux/hands/ryzenai.sh python tools/linux/hands/npu_check.py
#
# Two things Arch needs that Ubuntu doesn't (2026-12-01):
# - libonnxruntime_vitisai_ep.so wants libncurses.so.6; Arch has only libncursesw.so.6, the same library with wide
#   characters too. A link to it in external/ryzen-ai/compat, on LD_LIBRARY_PATH (nothing in /usr touched).
# - two of its libraries were linked asking for an executable stack, which glibc 2.41+ refuses to load ("cannot enable
#   executable stack"): onnxruntime_pybind11_state.so and libsystemc.so. Cleared once with
#   `patchelf --clear-execstack` (checked here, and done again if a reinstall brings the flag back).
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../../.." && pwd)"
RAI="${RYZEN_AI_DIR:-$REPO/external/ryzen-ai}"
[[ -x $RAI/venv/bin/python ]] || { echo "no Ryzen AI venv at $RAI/venv (run AMD's install_ryzen_ai.sh)" >&2; exit 1; }
mkdir -p "$RAI/compat"
[[ -e $RAI/compat/libncurses.so.6 ]] || ln -s /usr/lib/libncursesw.so.6 "$RAI/compat/libncurses.so.6"
SP=$(ls -d "$RAI"/venv/lib/python3.12/site-packages)
for so in "$SP/onnxruntime/capi/onnxruntime_pybind11_state.so" "$SP/lib/lnx64.o/libsystemc.so"; do
  [[ -f $so ]] && readelf -lW "$so" | grep -q 'GNU_STACK.*RWE' && patchelf --clear-execstack "$so"
done
set +u  # XRT's setup.sh and the venv's activate read unset variables
# shellcheck disable=SC1091
source /opt/xilinx/xrt/setup.sh >/dev/null
# shellcheck disable=SC1091
source "$RAI/venv/bin/activate"
set -u
# The venv carries its own libxrt_coreutil (2.26.89, from Ubuntu's XRT) without the rest of XRT, and that copy looks
# for libxrt_core.so.2 beside itself: "Failed to create runner: No such library .../voe/lib/libxrt_core.so.2". This
# machine's XRT (/opt/xilinx/xrt, 2.26 built from xdna-driver) comes first instead, whole.
export LD_LIBRARY_PATH="$XILINX_XRT/lib:$RAI/compat:$RYZEN_AI_INSTALLATION_PATH/onnxruntime/lib:$LD_LIBRARY_PATH"
exec "$@"
