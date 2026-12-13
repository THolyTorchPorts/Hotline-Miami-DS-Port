#!/bin/bash
# run.sh - melonDS per-room perf sweep.  usage: run.sh <name> [extra -D defines, e.g. -DHM_NO_PERFGOV]
#  1. python3 gen_sweep.py > sweep.txt            (scenario per room, see its docstring)
#  2. ROM build (HM_EMU16 HM_PERFLOG HM_TESTSAVE HM_TESTENV HM_SWEEP) into build/nds_sw_<name>, sweep.txt packed in nitrofs_sweep/
#  3. melonDS headless (lrfront_p6 frontend) over chunks of 28 rooms (a single long run crashed after ~40 rooms),
#  4. summ.py -> table (md) + json.   Compare two runs: summ.py --cmp a.json b.json
# Needs: nitrofs_sweep/ (hm.pak copy + music symlink + test_saves.dat), $FRONT (lrfront_p6), $CORE (melonDS libretro core, MELON_BIGRAM=1).
set -e
P=/home/claude/port; T=$P/tools/perf_sweep; N=${1:-run}; shift || true
FRONT=${FRONT:-/tmp/claude-0/-home-claude/5199373f-4268-555c-9244-365d73e6b350/scratchpad/lrfront_p6}
CORE=${CORE:-/home/claude/emu/melonds-lr/melonds_libretro.so}
OUT=${OUT:-$P/build/sweep_$N}; mkdir -p $OUT
python3 $T/gen_sweep.py ${GENARGS} > $OUT/sweep.txt
cd $P && make -j2 BUILDDIR=build/nds_sw_$N ELF=$OUT/hm.elf MAP=$OUT/hm.map ROM=$OUT/hm.nds NITROFSDIR=nitrofs_sweep \
  EXTRADEFS="-DHM_EMU16 -DHM_PERFLOG -DHM_TESTSAVE -DHM_TESTENV -DHM_SWEEP $*" > $OUT/build.log 2>&1
split -l 28 -d $OUT/sweep.txt $OUT/chunk_
for c in $OUT/chunk_*; do
  D=$OUT/nfs_$(basename $c); rm -rf $D; mkdir -p $D
  ln -s $P/nitrofs_sweep/hm.pak $D/hm.pak; ln -s $P/nitrofs/music $D/music; cp $P/nitrofs_sweep/test_saves.dat $D/; : > $D/testenv.txt; cp $c $D/sweep.txt
  $BLOCKSDS/tools/ndstool/ndstool -c $c.nds -7 $P/arm7/arm7_hm.elf -9 $OUT/hm.elf -b $P/icon.bmp "HM;sweep;x" -d $D > /dev/null
  MELON_BIGRAM=1 timeout 3000 $FRONT $CORE $c.nds $(( $(wc -l < $c) * 1250 + 6000 )) 0 $OUT/o_$(basename $c) /dev/null > $c.log 2>&1 || true
done
python3 $T/summ.py $OUT/chunk_*.log --md --json $OUT/summary.json > $OUT/summary.md
echo "done: $OUT/summary.md"
