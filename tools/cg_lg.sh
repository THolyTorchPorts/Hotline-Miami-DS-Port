#!/bin/bash
# cg_lg.sh <libgcc.a> <member (no .o)> <out.itcm.o>   (v1.5 CODEGEN)
# Extracts one libgcc member to <out> and renames every global symbol it defines to __I_<name>, so that the ITCM copy
# can live next to the normal libgcc one: ARM-state objects are redirected to the ITCM copy (cg_redir.sh), Thumb
# objects keep calling the main-RAM libgcc (a Thumb caller would need a ~10 cycle veneer to reach ITCM).
set -e
PFX=${PREFIX:-/opt/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-}
lib=$1; m=$2; out=$3
d=$(mktemp -d); trap 'rm -rf $d' EXIT
( cd $d && ${PFX}ar x "$lib" $m.o )
args=()
for s in $(${PFX}nm --defined-only -g $d/$m.o | awk '{print $3}'); do args+=(--redefine-sym "$s=__I_$s"); done
${PFX}objcopy "${args[@]}" $d/$m.o "$out"
