#!/bin/bash
# cg_redir.sh <libgcc.a> <object.o> <member...>   (v1.5 CODEGEN)
# Redirects the references of an (ARM-state) object to the ITCM copies of the given libgcc members (symbols __I_<name>).
PFX=${PREFIX:-/opt/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-}
lib=$1; obj=$2; shift 2
args=()
for m in "$@"; do
    for s in $(${PFX}nm -g --defined-only "$lib" 2>/dev/null | awk -v m="$m.o:" '$1==m{on=1;next} /:$/{on=0} on&&NF>=3{print $3}'); do
        args+=(--redefine-sym "$s=__I_$s")
    done
done
[ ${#args[@]} -gt 0 ] && ${PFX}objcopy "${args[@]}" "$obj"
exit 0
