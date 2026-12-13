# perf_sweep (v1.5 SWEEP)
Per-room melonDS performance sweep of every gameplay room. Files:
- `gen_sweep.py`  room list + scenario generator (reads the GameMaker project): calm phase, alarm (player teleported among the enemies), carnage (objBullet dropped on enemies / glass panels = natural kills, blood, gore, shards).
- `run.sh`        build ROM (driver = `runtime/gm_perf_gov.c`, `-DHM_SWEEP`), run melonDS in chunks, summarise.
- `summ.py`       PF/OS/OD/CEN lines -> per-room table (fps, late, L/D/P/S, C avg/max, instance census); `--cmp before.json after.json`.
- `roominfo.py`   room contents overview.
Driver commands (sweep.txt line: `room frames @rel:cmd ...`): spawn[free]:obj:x:y tp[free]:x:y kill in:KEY:val gset iset destroy shoot:N[:caliber] shootglass:N log.
PC harness (fast, census only): `HM_CENSUS=1 HM_SWEEP=sweep.txt HM_PAK=nitrofs_sweep/hm.pak HM_FRAMES=60000 build/pc/hmpc` (CEN/CED/CEG lines).
Governor off for before/after: `-DHM_NO_PERFGOV`. Sweep builds force 30 fps (gm_fps30_forced) so numbers are comparable.
