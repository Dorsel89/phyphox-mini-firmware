#!/usr/bin/env bash
# Sets up a Git Bash shell for building the firmware against an NCS
# installation made with the nRF Connect "Toolchain Manager"/nrfutil.
#
#   source tools/env.sh            # uses the NCS version pinned in west.yml
#   source tools/env.sh v3.4.2     # or name one explicitly
#
# The repository lives in a synced folder, so it is deliberately NOT turned
# into a west workspace (west would clone several GB next to it). Instead the
# installed SDK under C:/ncs is used and this repository is added as an extra
# Zephyr module (it provides the board, drivers and DT bindings).

_repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -W 2>/dev/null || pwd)"
_ncs_root="${NCS_ROOT:-C:/ncs}"
_ver="${1:-$(sed -n 's/^ *revision: *\(v[0-9.]*\).*/\1/p' "$_repo/west.yml" | head -1)}"

if [ ! -d "$_ncs_root/$_ver/zephyr" ]; then
    echo "NCS $_ver not found in $_ncs_root - install it with:" >&2
    echo "  nrfutil sdk-manager install $_ver" >&2
    return 1 2>/dev/null || exit 1
fi

# toolchains.json maps NCS versions to toolchain bundle folders
_tc="$(python - "$_ncs_root/toolchains/toolchains.json" "$_ver" <<'PY'
import json, sys
data = json.load(open(sys.argv[1]))[0]
for tc in data["toolchains"]:
    if sys.argv[2] in tc["ncs_versions"]:
        ident = tc["identifier"]
        print(ident.get("bundle_id") or ident.get("ncs_version"))
        break
PY
)"
if [ -z "$_tc" ] || [ ! -d "$_ncs_root/toolchains/$_tc" ]; then
    echo "No toolchain for NCS $_ver found in $_ncs_root/toolchains" >&2
    return 1 2>/dev/null || exit 1
fi
_tc="$_ncs_root/toolchains/$_tc"
_tcu="$(cygpath -u "$_tc" 2>/dev/null || echo "$_tc")"

export PATH="$_tcu/opt/bin:$_tcu/opt/bin/Scripts:$_tcu/mingw64/bin:$_tcu/bin:$_tcu/opt/nanopb/generator-bin:$_tcu/opt/zephyr-sdk/arm-zephyr-eabi/bin:$PATH"
export PYTHONPATH="$_tc/opt/bin;$_tc/opt/bin/Lib;$_tc/opt/bin/Lib/site-packages"
export ZEPHYR_TOOLCHAIN_VARIANT=zephyr
export ZEPHYR_SDK_INSTALL_DIR="$_tc/opt/zephyr-sdk"
export ZEPHYR_BASE="$_ncs_root/$_ver/zephyr"
export EXTRA_ZEPHYR_MODULES="$_repo"
# Git Bash would otherwise rewrite arguments such as -DFOO=/bar
export MSYS_NO_PATHCONV=1

echo "NCS $_ver, toolchain $_tc"
echo "repo module: $EXTRA_ZEPHYR_MODULES"
