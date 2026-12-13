#!/bin/bash
# run_sp.sh <name> <room-regex> [extra -D defines]: SPIKES agent variant of run.sh (own BUILDDIR build/nds_sp, chunks of 14 rooms, SPK lines kept)
set -e
export BLOCKSDS=${BLOCKSDS:-/opt/blocksds/core}
P=/home/claude/port; T=$P/tools/perf_sweep; N=$1; RX=$2; shift; shift || true
FRONT=${FRONT:-/tmp/claude-0/-home-claude/5199373f-4268-555c-9244-365d73e6b350/scratchpad/lrfront_p6}
CORE=${CORE:-/home/claude/emu/melonds-lr/melonds_libretro.so}
OUT=$P/build/sweep_sp_$N; rm -rf $OUT; mkdir -p $OUT
python3 $T/gen_sweep.py --rooms "$RX" ${GENARGS} > $OUT/sweep.txt
cd $P && make -j2 BUILDDIR=build/nds_sp ELF=$OUT/hm.elf MAP=$OUT/hm.map ROM=$OUT/hm.nds NITROFSDIR=nitrofs_sweep \
  EXTRADEFS="-DHM_EMU16 -DHM_PERFLOG -DHM_TESTSAVE -DHM_TESTENV -DHM_SWEEP $*" > $OUT/build.log 2>&1 || { grep -E "error|Error" $OUT/build.log | head; exit 1; }
split -l ${CHUNK:-14} -d $OUT/sweep.txt $OUT/chunk_
for c in $OUT/chunk_??; do
  D=$OUT/nfs_$(basename $c); rm -rf $D; mkdir -p $D
  ln -s $P/nitrofs_sweep/hm.pak $D/hm.pak; ln -s $P/nitrofs/music $D/music; cp $P/nitrofs_sweep/test_saves.dat $D/; : > $D/testenv.txt; cp $c $D/sweep.txt
  $BLOCKSDS/tools/ndstool/ndstool -c $c.nds -7 $P/arm7/arm7_hm.elf -9 $OUT/hm.elf -b $P/icon.bmp "HM;sweep;x" -d $D > /dev/null
  MELON_BIGRAM=1 timeout 3000 $FRONT $CORE $c.nds $(( $(wc -l < $c) * 1250 + 6000 )) 0 $OUT/o_$(basename $c) /dev/null > $c.log 2>&1 || true
  rm -rf $OUT/o_$(basename $c)* $D
done
python3 $T/summ.py $OUT/chunk_??.log --md --json $OUT/summary.json > $OUT/summary.md
echo "done: $OUT/summary.md"
