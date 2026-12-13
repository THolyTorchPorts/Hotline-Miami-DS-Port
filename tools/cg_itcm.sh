#!/bin/bash
# cg_itcm.sh <object.o> <function...>  (v1.5 CODEGEN)
# Moves the named functions of a -ffunction-sections object into ITCM by renaming their .text.<fn>[.clone] sections
# to .itcm.<fn>[.clone]; the BlocksDS linker script collects *(.itcm.*) into the 32 KB ITCM. No source edits needed.
PFX=${PREFIX:-/opt/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-}
obj=$1; shift
args=()
while read -r s; do
    b=${s#.text.}
    for f in "$@"; do
        case $b in "$f"|"$f".*) args+=(--rename-section "$s=.itcm.$b,alloc,load,readonly,code,contents");; esac
    done
done < <(${PFX}readelf -SW "$obj" | sed -n 's/^ *\[[ 0-9]*\] \(\.text\.[^ ]*\) .*/\1/p')
[ ${#args[@]} -gt 0 ] && ${PFX}objcopy "${args[@]}" "$obj"
exit 0
