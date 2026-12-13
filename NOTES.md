# HM DS port - working notes (persist context here!)
Source extracted: /home/claude/hm/hotline_miami_source (from hm_source.rar). Music: user's hm_music.zip (later).
Toolchain: /opt/wonderful/toolchain/gcc-arm-none-eabi (gcc 14 built from source, picolibc installed),
  BlocksDS core at /opt/blocksds/core. host tools: /home/claude/tc/hostbin (flex, fake makeinfo).
Port dir: /home/claude/port
  tools/gmxload.py  : project -> build/project.pkl   (python3 gmxload.py <srcdir> ../build/project.pkl)
  tools/gmlc.py     : GML -> C transpiler: python3 gmlc.py ../build/project.pkl ../gen
  runtime/          : GM 1.4 runtime in C (gm_*.c), plat_pc.c = headless PC test harness (PPM frames)
  Makefile.pc       : builds build/pc/hmpc (needs hm.pak; env HM_PAK, HM_FRAMES, HM_DUMP_EVERY, HM_INPUT)
Design: view 480x270 -> screen 256x192, render_scale=192/270=0.7111; sprites prescaled offline (tscale_q/128).
  floor tiles depth>=1000 + baked gore => world bg composite (gm_bg.c) -> NDS BG bitmap streaming.
  everything else -> display list of quads -> NDS 3D engine.
Pak format: see runtime/gm_rt.h (PakHeader 'HMDS').
User output: C:\Users\JonasLaptop\Desktop\Ports_DS\Output (own project structure + .nds)
Controls: Dpad move, stylus (bottom screen) aim, R attack, L pickup/throw, START pause.

## Status 2026-10-17 21:00
- v0.1 ROM delivered (Output/HotlineMiamiDS). On REAL DSi: ~1fps, black textures, floor not visible on top (gradient objBackgroundColor covers BG3), lighting wrong.
- Emulator: melonDS libretro core patched (/home/claude/emu/melonds-lr): env MELON_BIGRAM=1 (16MB+134MHz in DS mode),
  MELON_TRACEPC=N (PC/stack trace). Frontend /home/claude/emu/lrfront core rom frames every outdir [inputs]. DeSmuME core built in emu/desmume-lr.
- make TARGET=debug -> build/HotlineMiamiDS_debug.nds (debug console bottom, timing L/D/P ms, test save from nitrofs_dbg).
- Measured metro level (134MHz): Logic 17ms, Draw 61ms, Present 7ms.
- User requirements (latest): 30fps; top=game, bottom=HUD(score, dialogs, info)+minimap; D-pad move, R attack, L interact/pickup,
  START pause, A/B/X/Y nothing; stylus = relative cursor; only levels: tutorial, metro(prelude), Jacket house, next level for now;
  compress textures/SFX, text legible; fix lighting; frustum culling/chunks.
- Pending uncompiled changes: fast compares (FKEY), trig tables, hw sqrt, bbox cache, merge-sort draw, radial circles, scanlines off, clear colour timing.

## Session 21:20 — v0.2 delivered
- 30Hz display / 60Hz logic (main.c), frustum culling (gameplay rooms only), live tiles pre-sorted per room + culled, gore predraw every 4th call.
- Upload staging buffer 64KB; FIX: do_uploads now resets stage_pos/up_bytes even with no queued uploads (leaked staging deadlocked all texture uploads -> empty main menu / black textures).
- Under-floor routing (gm_dl_under -> HBlank backdrop) only in gameplay rooms (gm_hud_mode); big-surface software path (swreq) only in gameplay.
- Bottom screen: 8bpp 3-3-2 HUD + minimap. Controls: D-pad, R=mb1+Space, L=mb2, START=Esc/Enter, SELECT=R, stylus relative.
- SFX IMA-ADPCM 16384Hz. Devolver white bg.
- Known: menu title clipped on the right; menu draw ~88ms/60f-avg in debug build (TitleUpdated step ~5.7ms); HUD score text unverified; music not done.

## Phase A/B/D (visual agent, 2026-10-18) — VRAM/textures, 256x192 fit, camera/controls
Files: runtime/plat_nds.c, runtime/gm_draw.c, tools/mkpak.py, + one block in runtime/gm_rooms.c (leave_room). Pak regenerated
(build/hm_vis.pak -> nitrofs/hm.pak, ~14MB). Test ROMs: build/vist.nds (HM_EMU16+HM_TESTSAVE, nitrofs_vis/ has test_saves.dat),
release build/vis.nds. Emulator input timing is not deterministic: press A every ~150 frames to get through level select.
- 2D/3D blending: REG_BLDCNT = ALPHA | SRC_BG0 | DST_BG3 | DST_BACKDROP. Without it every translucent 3D pixel (shadows, alpha
  sprites, A3I5/A5I3 edges, the dark-room quad of gm_native) was shown OPAQUE over the floor = the "black blocks".
- Texture cache: frames > 64KB (tlFloorTiles 1024x512 used by live tiles, fntGrade) are never uploaded whole (they evicted the
  whole VRAM every frame = sprites/bodies blinking); tex_subrect() uploads only the 8-aligned texel rect a quad samples (uo/vo).
  tex_reserve refuses > 128KB. Palette slot exhaustion now evicts LRU instead of failing forever.
  Missing sprite frame -> draw nearest resident frame of the same animation (torso/weapon/bullet never vanish) and prefetch
  frame+1 when upload budget is free.
- Polygon ID: every translucent poly (alpha<31 or A3I5/A5I3 texture) gets a cycling id (was 0 for alpha-31 A5I3 polys ->
  overlapping ones dropped pixels). Vertex budget: count 8 verts for polys crossing the screen edge (6144 vert RAM).
- Textured quads snapped to whole pixels (no hairline seams between adjacent wall/tile quads, crisp glyphs); thin quads keep
  sub-pixel coords. BG3 affine is latched in VBlank with the 3D swap (floor scrolled 1 frame before sprites + tearing).
- mkpak: sprites whose source alpha is binary (all but 1) are encoded 4bpp (<=15 source colours, box-filtered pixels mapped back
  to the source palette) or 8bpp colour-0-transparent: crisp, opaque polys, half the VRAM (chapter screen houses+palms+fonts
  did not fit -> chapter title missing). Fonts: thresholded coverage (alpha>=96), white, 4bpp, stored at 0.533x (the scale
  menus / pause / bottom GUI use) so glyphs are sampled 1:1.
- Room colour is the backdrop in every room (rmDevolver = 0xDEE9EA off-white + vignette + aqua/fuchsia fade, as on PC).
  Letterbox bars always drawn in fitted rooms (computed from view size, not the last projection).
- Bottom screen: GUI fitted to y 0..144 (HUD_CY = 96*gm_hud_k), minimap in the band below (64..192 x 148..189).
  GUI text whose line height < 10px is grown about its anchor (max 2.2x, clamped to stay on screen).
- Pause: draw_sprite_ext accepted only pak sprites (screenshot never drawn); the screen_save dynamic sprite is now drawn as an
  exact full-screen quad (no letterbox) so the frozen frame matches the game. Persistent rooms keep their views on leave
  (gm_rooms.c leave_room) -> no camera jump after unpausing.
- Input: R = 'R' (restart) only while objPlayerDead + objEffector exist and no objPlayer (alive: attack/Space as before);
  SELECT no longer restarts. A = Enter while objMaskMenu exists (mask select; D-pad = W/S scroll, R/click also selects).

## Phase C (perf agent, 2026-10-18) — measured in melonDS (MELON_BIGRAM, 134MHz), debug ROM, ms per drawn frame
Room                     before            after (L / D / P, vblanks per 60 frames; 120 = 30 fps)
- metro (rmTrainstation)  v206 L31 D20 P5   v124 L6 D17 P12 (P now includes bottom-screen HUD; mask menu up)
- tutorial (rmTutorial)   v165-367 L17-42   v120 L9 D16 P7
- apartment entrance       -                v119 L4 D10 P6
- dream dialogue (rmDream1) v420 P101       v119 L2 D11 P13
- rmSequence1 (Jacket apt) -                v120 L4 D19 P8
- main menu                v414 L33 D75     v339 L31 D55 P27 (bound by DrawOp memory traffic: 6x surface replay)
Room loads: rmDream1 6167ms -> ~1.3s, rmSequence1 ~1.9s -> (bg composite now integer); heap high-water (sbrk) 0x02910000 (~9.1MB of 16MB).
Changes (runtime):
- gm_collide: 64px uniform grid for static instances (+dynamic list, validated once per step, PC self-check HM_GRIDCHECK=1),
  family bitsets, per-entry object ids, cached bbox constants per (mask,scale,angle), cached cos/sin, 16.16 per-pixel mask test.
  Native scrCollisionLineExt (enemy line of sight): candidates gathered once for the swept box, early exit (exact semantics, self-checked).
- gm_core: per-event instance arrays (gen counter), alarm bitmask, single-pass animate, float tests as bit tests, hot Inst fields first,
  var lookup last-hit cache, subtree instance counts, frustum culling only for pure world objects (gmlc purity analysis),
  impure draw events re-run on undrawn logic steps with output suppressed (timers in draw events keep 60 Hz), loop-guard reporting.
- gmlc: draw-event purity lists (gm_draw_fns_pure/impure), draw calls guarded by GM_DRAWING(), NATIVE_SCRIPTS
  (scrCollisionLineExt, sleep -> no-op: the GML busy-wait spun 200000 iterations per call = freezes on date screens).
- gm_builtins: file_exists sees debug test saves (chapters were locked in emulator), fixed-point merge_color, fast integer string().
- gm_rooms: room_set_view 399x255 -> 480x270 (menus fit/centred), room-load phase timing in debug console.
- gm_native: tutorial + dream lighting = ONE constant black quad (alpha 0.55), no per-frame light surface (#19).
- gm_raster: clip before setup, per-row 16.16 stepping, convex span early-out, opaque fast paths.
- (other agents' files, surgical) gm_bg.c: tile blit 16.16 + integer box-filter downscale (was 6 s of soft-float on dream load).
  plat_nds.c HUD only: bottom screen cached in 16-row bands (hash of ops), time-sliced (~4.5ms budget via REG_VCOUNT),
  radial vignettes skipped on sub screen, new HUD list only when the previous one is fully drawn; debug build renders HUD
  off-screen and adds its time to P.
Known/left: menu still ~10 fps (needs a plat-level surface replay op / GX matrix); red untextured squares seen top-left in
gameplay (visual agent); level-select/mask menu need R or A (A works in menus only).

## Session 03:10 — v0.4 delivered
- Integrated visual (A/B/D) + perf (C) agents; ROM build/HotlineMiamiDS_v04.nds (16.7MB) -> Output/HotlineMiamiDS. Smoke-tested t16.nds in melonDS: menu ok, tutorial + bottom dialogue ok.
- Open: main menu ~10fps (title surface replayed 6x/frame -> needs single replay-with-matrix op in plat_nds), dialogue portrait clipped right, pause screenshot reddish floor stripes, red squares top-left in some rooms (perf agent saw them), verify bullets & R restart, music.

## v0.5 music (music agent, 2026-10-18)
Files: tools/mkmusic.py, runtime/plat_music.c (new), nitrofs/music/*.adp (23 tracks, 43.3MB), small hooks: gm_builtins.c
gm_audio_update() -> plat_music_update(); plat_nds.c sound section (music stubs removed; plat_sound_stop/gain never touch
plat_music_chan() and only kill an SFX voice that can still be playing); plat_pc.c logs [music] play/stop/vol.
nitrofs_dbg/music and nitrofs_mus/music are symlinks to nitrofs/music (ndstool follows them). No Makefile change (wildcard).
- GML side is unchanged: the game's sxeasy_play/stop/setVolume are GML scripts over audio_create_stream /
  audio_play_sound / audio_stop_sound / audio_sound_gain / audio_destroy_stream (GMS port of the FMOD wrapper), already
  routed in gm_builtins.c to plat_music_play(normalised name "paris2.ogg")/stop/volume. Name -> nitro:/music/<base>.adp;
  missing tracks (Bridal, CocaineCowboy Lady) = silence. Note GMS semantics: sxeasy_setVolume(v) = gain v/100+global.mvol,
  i.e. pause/fades do NOT change the volume on PC either; only the menu MUSIC % option does (faithful).
- Format: mono 4-bit IMA-ADPCM @16384Hz (sources are 22050Hz stereo ~125kbps MP3; 22050 would be 61MB). Encoder = greedy
  with 1-sample lookahead (~32dB SNR vs resampled source). Header has loop sample + decoder state -> sample-exact loop.
  Rebuild: python3 tools/mkmusic.py [mp3dir] [outdir] [rate]  (~90s; skips up-to-date files; rate is in the header, so a
  22050 build works without code changes).
- Playback: one libnds channel loops an 8KB PCM16 ring (soundPlaySample, so SFX/maxmod arm7 untouched); TIMER2 (/64,
  reload 16*T, T=0x1000000/rate) ticks every 512 samples phase-locked to the channel, TIMER3 cascades (chunks played,
  resyncs after lost ticks); IRQ decodes ADPCM into played slots 6 chunks ahead. Compressed ring 48KB (6s) refilled by
  2KB freads in gm_audio_update (no FS access in IRQ) -> room loads up to ~5s don't starve. RAM 56KB bss, no malloc.
  CPU estimate ~0.1ms/frame decode + a 2KB fread every ~0.25s.
- Verified in melonDS (patched frontend dumping audio: scratchpad lrfront_wav.c, env LR_RAW=file, 32768Hz s16 stereo):
  Devolver->HorseSteppin (menu), level select Metro -> Paris2 through room loads with ncc 0.99 vs source, no gaps;
  loop seam test (6s truncated track) continuous across 3 loops. PC harness: New Game -> stop + Static.

## v0.5 logic (logic/flow agent, 2026-10-18)
Files: tools/gmlc.py (DS_PATCHES), gen/ (regenerated: VAR ids shifted, asset ids unchanged -> pak still valid),
runtime/gm_core.c, gm_rooms.c, gm_native.c, gm_builtins.c (ds_world_begin/end), plat_nds.c (input A, fade hook,
dark-map palette + not-resident fallback), plat_pc.c (BTNA input). Test ROMs: build/logic.nds, build/logic16.nds (HM_EMU16), built with NITROFSDIR=nitrofs_logic
(symlinks: nitrofs_gfx/hm.pak = the graphics agent's new-format pak + nitrofs/music). The runtime now NEEDS that pak:
with the old nitrofs/hm.pak sprites are missing on DS and the PC harness segfaults in gm_bg_blit_frame (use HM_PAK=build/hm_gfx.pak).
- gmlc DS_PATCHES: (target 'scr:<name>' | 'obj:<obj>:<type>:<num>', old, new) string patches on the GML before
  compiling; every `old` must match exactly once (fails loudly). Regenerate: cd tools && python3 gmlc.py ../build/project.pkl ../gen
- #15 main menu: scrInitMainMenu -> START GAME / CONTINUE only (selectionMax=1, alt[2..4] stay "" from scrMainMenuReset);
  Esc/B on the top level no longer starts EXIT GAME. W/S wrap 0<->1, Enter/A selects (PC-verified).
- #7 camera froze after an execution: objEffector step captured vlastx, its draw restored the view to it; an execution
  re-creates objPlayerMouse AFTER the effector in the instance list, so the player's camera update was undone every frame.
  Patched to subtract only the shake offset (dsshakex/y) -> order independent (PC: HM_CHEAT respawn test).
- #12 floor change: the persistent player walking through a floor change + the room fade rects are drawn by objEffector in
  screen space (after scrScoreDrawStory's ortho projection) -> routed to the bottom HUD screen = "player goes to the bottom
  screen". Wrapped in ds_world_begin()/ds_world_end() (keeps gm_cur_world=1 -> top screen). + hardware fade (#5).
- #5 every room change / game_load / game_restart: gm_step calls plat_fade_out(8) (blocks, master brightness both engines
  -> black, last frame stays), switches, then plat_fade_in(8, hold 4 vblanks) stepped in the vblank IRQ (plat_nds.c).
- #8 metro could not be finished: enter_room ran the ROOM CREATION CODE also when a persistent room was re-entered;
  rmTrainstationEntrance's creation code does global.done=0 -> coming back up with the briefcase reset the objective, the
  train never came. Now only when instances are created fresh (GM semantics). Demo end: objScoreDetails' room_goto(next)
  -> game_restart() (the RAM "skip" flag makes objDevolver go straight to rmMenu). PC-verified whole chain with cheats:
  metro -> briefcase -> train wave -> car -> rmAlley -> (hobo) -> car -> rmScore -> rmScoreDetails -> rmMenu.
- #14 restart: game_save slots live in RAM for the session, so the pause "Restart" (game_load restart.dat) in the tutorial
  loaded the metro's restart.dat. gm_level_room = last room entered fresh (not rmPause / back from it, not a floor change
  carrying the persistent player); each save slot records its level (restart.dat: the pending room_goto target of the
  chapter title; tempsave: gm_level_room). A load whose slot is missing or of another level -> restart_level_fresh():
  drop non-persistent + player instances and all room stores, restore the globals snapshot taken at the level's fresh
  entry, re-enter the level room. Entering a room without stored instances also drops its stashed gore composite.
- #6 A (gameplay) -> gm_btn_accept; gm_core dialog_accept() delivers a press as objPhoneConversation's global-left-press
  event only (never a click: no attack). Mask menu keeps A=Enter, menus keep A=Enter+click.
- #3 lighting (gm_native.c): PC model (white surface minus objLight colour*strength radial circles minus c_gray halos of
  player [+ enemies + hobo in the tutorial], subtracted from the screen) evaluated on a 64x48 grid -> A5I3 texture
  (alpha = average darkness, 3-bit index = tint: channels the lights left -> dim colour palette hm_dark_pal), rebuilt
  only when view/lights/halos change (hash), one screen quad. Dream rooms: lights >= 40% so the 3 masked men are always
  in a (tinted) spotlight, the speaker's goes to 100% (scrGetMessage). Base darkness 228/255. melonDS-verified (dream
  spotlights, tutorial halos). If the dark texture isn't resident yet a 0.9 black quad is drawn (no lit flash).
- PC harness test hooks (gm_core.c, PC only): HM_CHEAT="f:kill,f:tp:x:y,f:spawn:obj:x:y,f:gset:global:v,f:respawn,f:log",
  HM_VIEWLOG=N (room/player/view/dialogue/global.done/menu state every N frames), HM_OBJLOG="obj:var:var,obj2",
  HM_DSLIGHT=1 (DS lighting on PC) + HM_DARKDUMP=frame (dark.ppm), BTNA input key. NOTE: HM_GOTO straight into a level
  skips the title's key setup (global.upkey...): go via rmMenu first (HM_GOTO=30:rmMenu,230:rmTutorial).

## v0.5 graphics (gfx agent, 2026-10-18)
Files: runtime/gm_draw.c, gm_draw.h, gm_bg.c, gm_raster.c, gm_assets.c, plat_nds.c (render/HUD/pause parts), tools/mkpak.py,
gm_rt.h (PakSprite mip_qx/qy in the old pad, PakFont mip fields, PakFrame bbox) + tiny hooks in others' files: gm.h GM_DRAWING()
(gm_draw_elide), gm_builtins.c mouse_x/y -> gm_screen_to_world(), gm_core.c culling rect -> gm_view_visible_rect(),
gm_rooms.c leave_room -> gm_bg_leave(persistent). Pak: build/hm_gfx.pak (17.5MB) == nitrofs/hm.pak (nitrofs_dbg hardlink).
ROMs: build/gfx.nds (release, nitrofs), build/gfxt.nds (HM_EMU16+HM_TESTSAVE, nitrofs_dbg), build/gfxd.nds (debug console).
- Projection (gm_draw.c gm_set_projection): gameplay world (objPlayer or objPlayerDead exists) = native 1:1, 256x192 world px.
  The 480x270 GM view still drives logic; the shown rect is centred on player + (viewcentre - player)*192/hview (player keeps
  its old screen position; the HM camera leans 20% to the room centre). Everything else (menus, pause, chapter screens,
  bottom-screen GUI) = stretch-to-fit 256x192 non-uniform (proj_sx/proj_sy, M = diag(sx,sy)*R). No letterbox anywhere.
  WorldXf has sx/sy; BG3 affine / raster_world / mouse use the exact inverse. render_scale = 1.0 (pak header).
- mkpak: sprites stored at native scale (ts 128, <=256 texels/side), plus a prefiltered "mip" copy at 68/128 x 91/128
  (= the stretch scale) appended after the frames; runtime picks it when a sprite is minified (spr_tex_scale, TexRef.pad=1).
  Fonts: native atlas + mip atlas (thresholded, 4bpp). Per-frame opaque bbox (PakFrame.bx0..by1): quads trimmed (fill rate).
  Soft-alpha sprites keep A3I5/A5I3 (unchanged rule). sprWeapons_4.png is a 256x256 sheet (bat+pipe+crowbar+knife...):
  fix_sheet_frames keeps the first item, centred like the other frames (#10 "4 weapons on the floor").
- Text (gm_draw_text_): unrotated text at the mip scale = "pixel text" on an integer grid, glyph rects from the mip atlas
  (crisp 1:1). Bottom screen: fonts with line height < 13 px drawn 2x (exact 2x2 pixels); left-edge text wraps at x<166
  (portrait column stays free); dialogue lines (separate draw_text calls, shadow + cross-fade copies) are put in
  deterministic slots of 3 rows per original 18px line counted from the bottom. Top screen: only tiny fonts (<6.5px) doubled.
- Menu (#1/#13/speed): white bands/boxes on HW = 3D scanline overload (title drawn ~40x + surface replayed 6x -> ~44k px of
  polygon spans per scanline; melonDS does not emulate it). Now: black outline replays of a surface merged into ONE shadow
  1px down-right (gm_draw_surface_general), layered copies skipped when a later quad of the same texture rect is the same
  quad shifted < 0.9px (< 2.5px for flat-colour layers) (plat_nds compute_skips, 32-op window), quads trimmed to bbox.
  Debug "rl" = max per-scanline span sum: menu 15-44k -> 2.4-4.2k. Surfaces cleared+redrawn every step are not recorded on
  undrawn logic steps (gm_draw_elide; also skips the draw-call arguments via GM_DRAWING()). Menu v339 -> v147 vblanks/60
  frames (~10 -> ~24 fps): L13 (TitleUpdated step) D18 incl. P11.
- Pause (#11/#12): screen_save freezes the last presented frame (display list, BG3 affine/mode, backdrop table) instead of a
  software screenshot + 128KB texture; objPause's screenshot draw becomes a TEX_CAPTURE op where plat_present replays the
  frozen ops (normal-blend ops tinted like the screenshot, then a 35% black quad), BG3/backdrop/HUD+minimap stay frozen
  (sub_frozen keeps the sub screen in gameplay mode; additive glow discs of the frozen frame stay dropped). Big font
  atlases (>16KB) are uploaded per glyph rect (PAUSE title had no free 64KB VRAM block).
- gm_bg.c: composite built directly at 1:1 (no downscale buffer). Composites of persistent rooms are stashed on leave_room
  (2 slots, <=2.6MB) and restored on return -> gore survives pause / floor changes. Live tiles culled to the visible rect.
- Bottom screen: minimap top-left (3,3,80x56), fitted to the floor bbox, shows the visible rect, drawn over the GUI; GUI
  stretched over the whole screen (portrait fully visible). Subtractive sprite overlays (sprScanlines, 160 tiles) and no-op
  black add/sub rects skipped on the sub screen. gm_raster: axis-aligned fast paths (256x48 bar: fill 3.4ms -> 0.28ms,
  gradient 9.3 -> 2.1, alpha 7.6 -> 2.7). New GUI list at most every 4th frame, slice budget ~3ms.
- emit_quad: vertex/uv/alpha conversion with integer ops (pfx16). backdrop gradient: integer per-row path (3ms -> 0).
- Frame fallback (missing texture): only +-2 neighbouring frames that were on screen last frame (strips never show another item).
- Measured (melonDS, debug, ms/frame, v = vblanks per 60 drawn frames, 120 = 30fps): menu v147 L13 D18 P11; tutorial v216
  L18 (Enemy 11) D24 P21 (3d 10, sub 8); metro v174 L8 D22 P15 (3d 6, sub 7) before the 7.5Hz HUD throttle.
- Unverified: real-HW scanline load threshold (rl ~4k assumed OK), Richter dream room at 1:1 on DS (reached only via PC
  harness), pause in the metro / floor change visuals, DS-side cross-fade overlap of dialogue text (transient by design).
- PC harness: HM_OPDUMP=frame (+HM_OPDUMP_ALL=1: every 10th) prints display list + HUD ops (stderr) for analysis.

## Session 12:20 — v0.5 delivered
- ROM build/HotlineMiamiDS_v05.nds (65.8MB with music). Commit tool limit 30MB/file -> delivered as Output/HotlineMiamiDS/rom_partes/part0..3 + UNIR_ROM.bat (copy /b) and via chat download. Output still holds the old v0.4 HotlineMiamiDS.nds until user runs the bat.
- Perf regression after 1:1 zoom: menu ~24, tutorial ~17, metro ~21 fps (melonDS debug). v0.6 perf agent launched.

## v0.6 audio (audio agent, 2026-10-18) — louder music + SFX on the DSi speakers
Files: tools/mkmusic.py, nitrofs/music/*.adp (all 23 re-encoded, 43.3MB, same format/header), tools/mkpak.py (sound section
only), runtime/plat_music.c, runtime/plat_nds.c (sound section). gm_builtins.c unchanged (gain mapping was already fine).
- ROOT CAUSE: DS mixer = sample*vol/128*pan/128 per side; pan 64 (what music + SFX used) = HALF scale per speaker (-6 dB).
  Master vol 127 + DSi NITRO/DSP ratio 100% are already set by libnds enableSound() (checked in the arm7 source).
- Music: plays on a hard-L (pan 0) + hard-R (pan 127) channel pair (+6 dB); centred single channel if only one is free.
  plat_music_owns(ch) replaces the plat_music_chan() checks in the SFX code. Volume = GML gain*127 (the +25% hack is gone:
  default MUSIC 100% -> gain >= 1 -> 127; sxeasy_setVolume v/100+mvol clamps to 1).
- mkmusic.py: mono 16384 -> pre-gain to -18 LUFS -> highpass 30Hz + acompressor (-23dB, 2:1, soft knee) -> make-up gain
  iterated with ebur128 to -14 LUFS (+-0.15) -> alimiter ceiling -2 dBFS (sample peak; true peak ~-1 dBTP). Static = -24 LUFS.
  Processed with 3 s of wrap-around context on both sides (tail+track+head) then cropped -> compressor/limiter state at the
  loop seam equals a real loop; seam check (continuation vs track start) max diff 0.0000 on all tracks. Parallel (Pool),
  rerun with MKMUSIC_FORCE=1; files written atomically (.tmp + replace).
  Measured (decoded .adp, mono): before -10.1..-24.5 LUFS (crush -24.5, release -20.3, anewmorning -19.2, paris2 -17.4,
  static -31.8) -> after -14.0/-14.1 all (static -24.0); sample peaks <= -1 dBFS except 1-4 ADPCM overshoot samples in
  itssafenow/knock/musikk2/tothetop.
- SFX (mkpak.py): soxr resample (np.interp aliased 44.1k gunshots), gain from the SOURCE peak to -0.5 dBFS (max +12 dB),
  peaky SFX (crest > 15 dB) up to +4 dB more through alimiter; resampling overshoot of clipped sources -> limiter, not a cut.
  All-SFX integrated -13.2 -> -12.9 LUFS, median peak -2.7 -> -0.5 dBFS, min peak -19 -> -7 (police), quiet ones +6..+15 dB.
  Runtime: each SFX on an L/R pair at SFX_SIDE_VOL 88 * GMX volume per side (= +2.8 dB vs v0.5's centred 127); 2 channels
  per SFX -> up to 7 simultaneous SFX besides the music pair. Tune SFX_SIDE_VOL (plat_nds.c) for balance vs clipping.
- Clipping: ARM7 mixer hard-clips the per-side sum. Offline model of the mixer (dense synthetic gunfire every 0.12-0.6 s over
  a -14 LUFS track): music pair 127 + SFX 88/side clips ~0.2% of samples (+3 dB max overshoot), only on coincident peaks.
- melonDS (build/aud.nds, NITROFSDIR=scratch nfs -> build/hm_audio.pak = nitrofs/hm.pak with the new sound section spliced):
  per-speaker loudness Devolver splash SFX -22.7 -> -17.2 LUFS, menu music (HorseSteppin) -24.5 -> -16.7 LUFS, 0 clipped.
- PENDING: nitrofs/hm.pak still has the OLD SFX; the next full mkpak run picks the new sound code up automatically.

## v0.6 content (content agent, 2026-10-18)
Files: tools/gmlc.py (DS_PATCHES), gen/ (regenerated; function->file split order varies run to run, ids stable),
tools/mkpak.py (font section only), runtime/gm_draw.c (gm_draw_text_ pixel-text path), runtime/gm_core.c (PC-only
HM_CHEAT iset). Pak build/hm_ch1.pak installed to nitrofs/hm.pak (== nitrofs_dbg/hm.pak hardlink).
- Demo = Prelude + Chapter 1 (original story order, scrGetSequence/scrCarNextRoom/objInterlude untouched):
  metro -> car -> rmAlley -> rmScore -> rmScoreDetails [-> rmUnlock / rmWeaponUnlock] -> rmStore1 (Beard, L/R to talk,
  A advances) -> car -> rmInterlude (drive) -> rmSequence2 (answering machine, L facing it) -> rmSequence2Downstairs ->
  car -> rmChapter "NO TALK" -> rmApartment1Entrance <-> rmApartment1Upstairs -> car -> rmScore -> rmScoreDetails ->
  rmPizzaHut1 (Beard) -> car -> rmInterlude (drive home) -> END OF DEMO: objInterlude's room_goto(rmSequence3)
  (= Chapter 2 start) -> game_restart() -> rmMenu. The v0.5 game_restart in objScoreDetails is removed.
- Chapter select (CONTINUE): objLevelSelect create forces levels=1 (PRELUDE / CHAPTER ONE only) and clamps the
  pre-selected chapter (finishing No Talk unlocks levels[2] = OVERDOSE otherwise).
- PC-verified whole chain with cheats (scratchpad ch1/in_full.txt, HM_GOTO=30:rmMenu,210:rmScore
  HM_CHEAT=200:gset:sequence:17,500:tp:338:352,1500:tp:80:352,1990:tp:260:152,2900:tp:512:64,3200:tp:656:156,
  4200:tp:472:424,4400:kill,4600:tp:484:424,4800:kill,4900:tp:144:-30,5450:tp:240:128,6500:tp:224:336) -> rmMenu f6851.
  NOTE HM_INPUT lines must be sorted by frame (the reader stops at the first future event).
- Fonts: mkpak mip is now UNIFORM: TTF fonts (Justice / DJ Gross) at 91/128 (= GUI vertical stretch), pixel fonts
  (Lunchtime = fntDate/fntDetails, Lilliput Steps = fntScore/fntScoreUpdate/fntCreditList, A Font For Secrets =
  fntWarning/fntDescription) keep their native 1:1 atlas as "mip" (PakFont mip_qx=mip_qy=91 or 128).
  gm_draw_text_: unrotated text whose vertical on-screen scale is 0.6..1.25x the mip scale is drawn with whole-pixel
  uniform glyphs at 1x (2x for tiny fonts: hud lh<13, top lh<6.5), snapped to the grid; never squashed by the
  256x192 stretch (lines grow ~1.33x wider in menus). Text recorded into a menu surface is laid out in predicted screen
  px (current stretched projection / surface scale) and converted back, so the replay lands on the grid. Bottom screen:
  left-edge text wraps at x<166 (portrait column), dialogue lines keep the 3-rows-per-line slots. Rotations <= 8 deg
  (HUD score/ammo wobble, score screen) are dropped for text. Dialogue fntScore = native 1x (9 px caps).
- objScoreDetails: centred PLAY STYLE block moved to y=50 (wider DS glyphs overlapped LEVEL / HIGHSCORE columns).
- Tutorial prompts (scrGetMessage PC branch): mouse/space/shift/scroll -> R / R on the floor / L / stylus; movement
  line = "the D-PAD and the STYLUS". (Shift-look has no DS button; prompt says stylus.)
- Unverified / known: rmUnlock / rmWeaponUnlock screens not reached in the test (score too low); big designed-
  non-uniform texts (score "9000/10500PTS" x0.65, layered smear copies) still use the general path; menu text sways
  with the view angle (surface replay rotation) so it is not exactly pixel aligned there.

## v0.7 content (content agent, 2026-10-21)
- END OF DEMO REMOVED: the v0.6 objInterlude (rmSequence3 -> game_restart) and objLevelSelect (levels=1 clamp)
  DS_PATCHES are gone -> original story flow + original chapter unlocking (global.levels via scrShowDate /
  objScoreDetails, LOCKED titles, levels=15 until Jacket's campaign is done). PC-verified: ... rmPizzaHut1 ->
  rmInterlude -> rmSequence3 (Chapter 2) f6851; CONTINUE after the Metro opens CHAPTER ONE, CHAPTER TWO shows LOCKED.
- gm_draw_text_ pixel text generalised: atlas + integer multiple chosen per draw (mip x1..4 / native x1..4, closest to
  the wanted vertical size, never below mip x1), so designed scales (unlock "NEW MASK", extrusions with scale 1..1.5,
  x0.75 texts) also get uniform whole-pixel glyphs; on the top screen a choice wider than the screen steps down
  (N, native -> mip) and a designed squash that still does not fit keeps the general path (score "9000/10500PTS").
  New font_cache_nat (native glyph rects); op.tex.pad = atlas (0 native, 1 mip).
- gm_string_width x text_xcomp(f): in the stretched GUI projection (non-world, sx != sy) it returns the width the
  text really takes with uniform glyphs (= chosen glyph scale / proj_sx), so side-by-side GML text (credits letters,
  "HIGHSCORE: "+value, HUD score box) lines up. World text / gameplay projection unchanged (factor 1).
- plat_nds.c: no minimap while objMaskMenu exists (mask column + name use the left side of the bottom screen).
- Bottom-screen text on DS == PC harness (software raster): melonDS-verified crisp 1x fntScore dialogue + tutorial
  prompts ("PRESS R", "THE D-PAD AND THE STYLUS"), mask select, HUD score, level title. No solid-quad fallback exists
  for fonts (raster_op skips a quad whose texture is unavailable). The "cubes" the user saw = v0.5's 2x-doubled
  squashed mip glyphs (fixed since v0.6 fonts).
- Screens checked in the PC harness: main menu, level select, score, score details, weapon unlock, mask unlock,
  rmPart (PART ONE / PHONECALLS), rmCredits, rmBandCredits (letter extrusion still busy but readable at rest).
- Unverified: rmBikeEnding / final credits room text in melonDS (LEVELS-C walks those rooms), real-HW scanline load
  of the bigger pixel text in menus.

## v0.7 ui (UI/CONTROLS agent, 2026-10-22)
Files: runtime/plat_nds.c (input, LOOK button in sub_render, power exit), runtime/gm_builtins.c (ds_cursor_update,
display_mouse_*, mouse_x/y), runtime/gm_draw.c (zoom_center + gm_look_t), runtime/plat_pc.c (plat_set_mouse),
tools/gmlc.py (2 hint strings), arm7/source/main.c + prebuilt arm7/arm7_hm.elf, Makefile (ARM7ELF if arm7/arm7_hm.elf exists).
ROMs: build/ui.nds (release), build/ui16.nds (HM_EMU16, melonDS).
- LOOK = PC SHIFT look-further, as a TOGGLE button at the bottom-right of the bottom screen (207..252 x 169..188, eye icon
  + "LOOK"; OFF dark/grey, ON magenta/white, cyan border while the stylus holds it). A touch that STARTS on the button (+4px
  slack) flips it and never moves the cursor; other touches = relative cursor. While ON, key 16 is held -> all GML look
  code works unchanged (aimfar in every player object, objEffector* factor 1.8). Shown only with objPlayer and no
  objMaskMenu (dialogue portrait/text do not reach that corner); reset to OFF on death (objPlayerDead) and on a new level
  (gm_level_room change). The button is drawn into the HUD tiles under it (re-rendered only when its state changes).
- Cursor mapping (was broken): the GML puts the cursor at objPlayer + (display_mouse - 128)*(480/256)*factor, but the DS shows
  the world 1:1, so the stylus cursor ran ~1.9x (LOOK 3.4x) too far = off screen. ds_cursor_update (once per step after
  input): d = stylus offset in world px, W = player + factor*d projected with the shown projection, clamped to 6..250 x
  6..186 (rotation included), display_mouse_* return the value that gives exactly that offset in the GML formulas,
  mouse_x/y = W. LOOK off: the clamp is written back to the relative stylus state (plat_set_mouse) -> the cursor sticks
  to the screen edge while the camera moves. LOOK on: not written back (the camera is travelling; clamp relaxes as it
  arrives). Not applied in menus or while objFinalDialogue(2) exists (screen-space cursor there). Gameplay stylus gain 2.0.
- Camera with LOOK: zoom_center's anchor factor (192/270, keeps the player's old screen position) eases to 1 with
  gm_look_t (10%/step like the GML camera) -> full PC look distance (view centre -> player + offset; cursor ~80% to the
  edge, player near the opposite edge, as on PC). Mask 7 (factor 2) works the same as PC.
- Hints (scrGetMessage DS_PATCHES): "Tap the LOOK button to look" / "for enemies out of view!", "Tap LOOK to look!".
- POWER button: stock BlocksDS ARM7 reboots on its own (no clean-up). arm7/source/main.c (= stock maxmod core) instead sends
  0x484D5857 on FIFO_USER_08 for the DSi power button (short press) and for SELECT+START+L+R; plat_running() (main loop,
  between frames) -> music + 16 SFX channels stopped, fade to black, exit(0): bootstub (TWiLight Menu++/hbmenu) -> back
  to the loader; none -> systemReboot() = DSi menu (DS: power off). ARM7 falls back to the stock exit after 6 s if the
  ARM9 never answers. Saves need no flush (each plat_file_write is fopen/fwrite/fclose). NOTE: fflush(NULL) hangs the ARM9
  (picolibc) - don't add it. Rebuild ARM7: cd arm7 && make -f /home/claude/tc/sdk/sys/arm7/main_core/Makefile.generic NAME=hm USE_MAXMOD=1
- Verified: PC harness (metro: cursor clamped at the screen corner, LOOK camera shift both directions, cursor on screen);
  melonDS build/ui16.nds tutorial: button OFF->ON->OFF by taps, drag with LOOK on = camera looks far, cursor stays on
  screen, cursor clamped at the edge with LOOK off; SELECT+START+L+R -> fade to black + "Stopping: shutdown" (DS-mode path
  of exit(0)); stock ARM7 compared. Unverified: the real DSi power-button IRQ (melonDS runs this ROM in DS mode) and the
  return into TWiLight Menu++ (needs its bootstub) - same code path as the combo after the FIFO message.

## v0.7 levels-a (LEVELS-A agent, 2026-10-21/22) — chapters 2-7 (Overdose .. Neighbors)
Files: runtime/gm_lvl_a.c (own), hooks: gm_core.c (lvla_autopilot call), gm_rooms.c (gm_room_drop_stores +
lvla_drop_stores_on_enter, store realloc without 2x slack), gm_bg.c (gm_bg_drop_stashes), plat_pc.c (input injection),
plat_nds.c (plat_poll_input -> lvla_inject, only with -DHM_LVLA_TEST). No gmlc DS_PATCHES.
- RAM fix: stored instances of persistent rooms + stashed bg composites are dropped when entering rmScore / rmChapter /
  rmInterlude / rmPart (finished level or scene is never re-entered): 70-280KB freed per level (PhoneHom 280KB).
- Test tooling: HM_AUTO="room[#n]@rel:cmd,...|T@step:cmd" room-relative autopilot (goto/spawn/destroy/iset/kill/tp/mouse/
  l/a/enter/click/esc/key/gset/drop/log), HM_AUTOA=N taps A during dialogue, HM_STEPMS=n logs slow PC steps.
  Works in melonDS too: build with EXTRADEFS="-DHM_EMU16 -DHM_LVLA_TEST -I<dir>" where <dir>/lvla_auto.h defines
  HM_LVLA_AUTO / HM_LVLA_AUTOA (input injected through plat_poll_input). Scripts: scratchpad lvla/rules.py (full
  ch2-7 walkthrough with kill/tp cheats), tour.py, run.sh, esheet.py/fsheet.py (contact sheets).
- VERIFIED, full story chain ch2-7 with cheats, PC harness AND melonDS (release-type ROM, EMU16): rmSequence3..8 (+
  answering machine, Downstairs), rmChapter titles, rmApartment2 Entrance/Upstairs, rmHouse1, rmDream2 + rmPart,
  rmHouse5, rmHouse2, rmHotelEntrance/Suite, rmBuildingFloor1-4 (phone call), rmPhoneHomEntrance/Upstairs, every
  rmScore/rmScoreDetails, stores (rmVideoStore1/2, rmBar1/2, rmStore2, rmPizzaHut2), rmInterlude drives -> ends in
  rmPart -> rmDream3 (Part 2 start). No crash, no stuck progression, no black/missing textures seen; bottom-screen
  dialogue/location text OK. PC only: rmSecretSewer round trip (crowbar grate -> croc dialogue -> ladder back),
  Boss2 (PhoneHom) fight: LOS -> dialogue -> cleaver fight -> player death -> R restarts at the checkpoint.
- DS room loads (debug console, melonDS): House5Downstairs 694ms, BuildingFloor1 365ms, Floor2 193ms, PhoneHomEntrance 262ms.
- Not a bug (test artifact): teleporting the player INTO the wall at the Floor4 phone (304,66) -> objPlayerMouse create
  `if !place_free -> x=global.executionx` puts him at (0,0) after the call. Real walking can't reach it (same mask);
  rules.py now uses 304,74.
- Open / unverified: in the melonDS chain run, ~600 vblanks of full black between the NEIGHBORS title and
  rmBuildingFloor1 (direct loads measured only 220-365ms; not reproduced, may be emulator contention / fade);
  score-grade white flash shown untinted on DS (cosmetic, 1 frame); real combat (cheats skipped fights) and
  rmHotel fat-men kills (forced die sprites) not played by hand.

## v0.7 levels-c (LEVELS-C agent, 2026-10-21/22) — chapters 14..end, Biker campaign, endings
Files: runtime/gm_lvl_c.c (own, registered from gm_native_init), hooks: gm_builtins.c BG_view_current,
gm_core.c HM_TESTENV (melonDS test ROMs read HM_GOTO/HM_CHEAT from nitro:/testenv.txt; -DHM_TESTENV only).
No gmlc DS_PATCHES, no pak change. Default `make` builds (65.8MB).
- rmBikeEnding: split views -> view 0 (Biker riding off) on the top screen, view 1 (scrolling credits) on the bottom
  screen (objBikeEnding draw re-run with view_current=1 in HUD mode). NEW: the room's two visible backgrounds
  (tlRoadEnd2 asphalt + tlRoadEnd grass/lane marks, htiled, hspeed -21) were not drawn at all (runtime has no room
  backgrounds; only room using one) -> drawn in an objBikeEnding pre-draw override, scrolled by gm_frame.
  melonDS: road + biker + palms on top, credits on bottom.
- rmHideout final dialogues (blocker): objFinalDialogue picks a question by the mouse Y band and a left click
  (unusable with the relative stylus cursor). Native step wrapper: D-pad up/down highlights question 1/2 (cursor
  parked in that band, so the GML draw sets select; stylus movement hands control back to the cursor), A or R
  confirms/advances. objFinalDialogue2 (secret ending, linear): A advances. PC-verified all 5 questions -> stop ->
  objLevelComplete -> ladder -> rmJanitors -> bike -> rmBikeEnding.
- PC harness chains verified (cheats/teleports): rmSequence14 -> Downstairs -> rmChapter -> rmBossClubFloor1/2/3 ->
  back down -> rmScore -> rmScoreDetails -> rmChapter (SHOWDOWN) -> rmMansionEntrance -> MainHall -> Balcony (boss) ->
  rmCredits -> rmPart -> rmRewind -> rmMCBar -> rmMCChapter -> rmNoodleShop -> score -> rmMCSequence2(+Downstairs) ->
  rmArcadeDownstairs/Upstairs -> score -> rmMCSequence3(+Downstairs) -> rmPhoneHomEntranceBiker -> Upstairs (CEO talk,
  computer hack, Jacket fight: Jacket kneel/kick -> done) ; rmJanitors -> rmHideout -> rmJanitors -> rmBikeEnding.
  (MCSequence4 chain between PhoneHom and Janitors not run end-to-end; rooms entered directly.)
- melonDS spot checks (HM_EMU16 test ROM): rmSequence14, BossClubFloor3, MansionMainHall, MansionBalcony, rmCredits,
  rmRewind, rmMCBar (dialogue bottom), rmNoodleShop, rmArcadeUpstairs, PhoneHomEntrance/UpstairsBiker (via MCChapter,
  floors OK), rmJanitors (+location text), rmHideout, rmBikeEnding. No crash / black textures seen.
- HARNESS NOTE: HM_GOTO straight into a later floor of a level (BossClubFloor2/3, PhoneHomUpstairsBiker) shows NO FLOOR
  (gradient only) on PC and DS: objSurfacer/room code depend on the level's normal entry; via rmChapter/rmMCChapter
  (HM_CHEAT gset:level:<room id>) or the natural chain the floor is there. Not a game bug as far as tested, but
  BossClubFloor3 floor on DS is verified only by the PC natural chain.
- Remaining/known: rmRewind date text ("July 22nd, 1989 / Miami - Florida", drawn 3x into a 3x surface then replayed
  at 1/3) is garbled/illegible on DS (6 s transition, cosmetic); rmCredits extruded letters smeared (same as PC
  raster, readable at rest); objFinalDialogue keeps the last D-pad choice between questions.

## v0.7 perf (perf agent, 2026-10-21/22) — bottom-screen raster throughput
Measured in melonDS (MELON_BIGRAM, HM_EMU16 + HM_PERFLOG + HM_TESTSAVE ROM build/perf7.nds, own BUILDDIR build/nds_perf7,
scratchpad frontend lrfront_p6 + q/inD.txt metro run). PF units 0.1 ms; "H tiles" = HUD 64x16 tiles rendered per 60 frames.
- Previous perf work checked: gm_perf_native.c (scrMoveSolidOn/Off, scrInstanceNearest, same semantics as the GML),
  gmlc NATIVE_SCRIPTS + regenerated gen/, gm_collide g_cell_bb prefilter + grid collision events: complete; PC
  HM_GRIDCHECK=1 metro run: 9549 grid / 1026 shape / 42 line checks, 0 mismatches. (A stale build/nds_perf7 built with
  other EXTRADEFS caused an undefined gm_pz link error: rm the BUILDDIR when changing EXTRADEFS.)
- ROOT CAUSE of the slow bottom screen (mask select, dialogue text): ~1 ms per HUD tile. (1) gm_raster's texture cache
  lookup was a linear scan of 512 entries per textured op (texture + palette = 2 scans per glyph/sprite, ~8 KB of
  cache-missing loads each) -> direct-mapped hint table (gm_raster.c tc_hint, misses/LRU unchanged); (2) the 16->8bpp
  conversion used a 32 KB LUT (data-cache miss per pixel) -> arithmetic, 4 px per iteration (C332x4, verified equal to
  lut332 for all 32768 colours, both bit-15 states); (3) subtractive quads: black destination pixels skipped, per-row
  constant factors (exact put_px formula).
- Dirty tracking: a subtractive op on a tile that is entirely opaque black (since the last op touching it) does not enter
  the tile hash (exact no-op) -> the mask menu's random(4) subtract bars no longer dirty all 48 tiles every frame.
- HUD list at 30 Hz while objMaskMenu exists (else 15 Hz); per-frame HUD budget 112 scanlines (~7 ms) when the last
  frame's CPU work ended within one vblank, else 48 (as before).
- Results (metro r20): mask select H tiles 160 -> 420 /60f (bottom screen ~2.6x faster), still 30 fps (v118), C 15.8 ->
  19.2 ms (the extra is HUD work done with slack). Gameplay HUD: tile demand fully met (300/60f) with S ~3.9 ms
  (dialogue/score text tiles refresh within the frame they change).
- PERFLOG-only instrumentation: " H tiles.. kN:.." line (raster time per op kind, 0.01 ms) after each PF line.
- NOT done (time-box): chunked floor composite (whole-room gm_bg_px still in RAM), gore particle caps, sleeping
  far-off enemies, 3D submit. Remaining hot spots in gameplay (melonDS PC sampling): soft-float (__aeabi_fadd/mulsf3
  ~16%), sprite_quad_fx/emit_quad, music/card reads ~5%. Mask menu still renders ~7 of ~20 changed tiles per frame
  (band colour cycling + rotating mask redraw columns 0-1 every frame); a 32px tile grid or sub-engine sprites for the
  mask column would be the next step.
ROMs: build/perf7.nds (HM_EMU16+PERFLOG+TESTSAVE, nitrofs_dbg), build/perf7_rel.nds (release config, nitrofs).

## v0.7 levels-b (LEVELS-B agent, chapters 8-13, 2026-10-22)
Files: runtime/gm_lvl_b.c (DS test input), runtime/gm_core.c (HM_CHEAT room-relative block), runtime/plat_nds.c
(1 HM_TESTENV-only hook line in plat_poll_input), runtime/gm_lvl_c.c (testenv line buffer 1024 -> 4096),
tools/gmlc.py (3 DS_PATCHES tagged LEVELS-B, gen/ regenerated). Default `make` builds (HotlineMiamiDS.nds).
- PC harness: whole story chain of ch8-13 walks with cheats (scratchpad lvlb/c8,c9,c10,c11b,c13b.txt + chain.sh,
  ~25 s for all): rmSequence9 -> rmChapter -> rmHouse3 Downstairs/Basement/Upstairs -> score -> rmStore3 -> drive
  -> rmSequence10 -> Swat Downstairs/Upstairs -> rmPizzaHut3 -> rmSequence11 -> House4 Middle/Left/Right/Upstairs ->
  rmVideoStore3 -> rmSequence12 -> Office Entrance/Floor2/Floor3 (biker fight) -> rmBar3 -> rmPart (PART FOUR) ->
  rmSequence12b/12c -> rmHospitalTitle -> HospitalCutscene -> HospitalTopFloor -> HospitalEntrance ->
  HospitalTransition -> rmSequence13 -> PoliceHQ Floor1/2/3 (files) -> score -> rmSequence14 (LEVELS-C).
- melonDS (HM_EMU16+HM_TESTENV ROM, scratchpad lvlb/emu.sh): ch8, ch9, ch10, ch11 chains complete on the DS with no
  crash / black or missing textures; chapter titles, score screens, drives, floor changes, dialogue OK.
- HM_CHEAT "room+N" / "room*K+N" entries now count LOGIC steps (gm_frame) -> the same script works on PC and DS.
  DS test ROMs (HM_TESTENV): "in:KEY:val" injects MX/MY/MB1/MB2/BTNA/ENTER/ESC/SPACE/letters (held until 0).
- FIX: objEffectorHouse (all apartment/story rooms) drew its fade, scrDrawPlayer and the TV-static glitch ("brus",
  sprNoise) in screen space -> routed to the bottom HUD screen on the DS (static over the dialogue in the ch12
  hallucination rmSequence12c, also any brus flicker in apartments). Wrapped in ds_world_begin/end like objEffector.
- Note: the ch12 rmSequence12c script (objDreamPlayer) only continues once its dialogue is over AND the player is
  near (scrLook/100px): a DS test with too-slow A presses got stuck there = test artefact, not a game bug.
- Possible regression for the UI agent (unconfirmed): since the v0.7 ui clamped cursor, the PC test's answering-
  machine interaction (tp next to it, MY:10, MB2) no longer sets global.done (car then goes to rmInterlude instead
  of the chapter). Scripts now force gset:done:1. Verify on DS that L at the answering machine still works.
- melonDS after the fix: ch12 (rmSequence12b/12c static now on the top screen, hospital title/cutscene/top floor/
  entrance/transition) and ch13 (rmSequence13, ASSAULT title, PoliceHQ floors 1-3 + dialogue) progress on the DS.
  Not inspected in detail: objDizzy noise on rmHospitalTopFloor, score after PoliceHQ on DS (PC OK).

## v0.7 perf2 (perf/stability agent, 2026-10-22) — cut short by the usage budget
Files: runtime/gm_builtins.c (ds_cursor_update only). ROM build/perf8.nds (own BUILDDIR build/nds_perf8), PC harness
build/pc_perf8 (scratchpad perf8/Makefile.pc).
- FIX answering machine / aim near screen edges (coordinator + LEVELS-B report): the v0.7 ui cursor clamp clamped x and
  y SEPARATELY (changed the aim direction near an edge) and also clamped while the player itself was off screen (camera
  still travelling after a room entry / teleport) -> a bogus offset was written back into the relative stylus state and
  the aim stayed sideways (PC test: dir 352.8 instead of 90, global.done never set). Now the clamp moves the cursor
  ALONG the player->cursor ray (point_direction kept exactly) and only while the player is on screen.
  PC-verified: rmSequence9 tp 260,176 + MY:10 + MB2 -> dir 90, objPhoneConversation starts, done=1 (LEVELS-B scripts no
  longer need gset:done:1 for this). Default config builds (build/perf8.nds).
- NOT done (budget): (1) cinematic camera framing (view size changes in story moments), (2) vanishing sprites audit,
  (3) death -> R restart stuck state, (4) perf work (soft-float, gore caps), and objDizzy (rmHospitalTopFloor /
  rmHospitalEntrance): its noise + additive radial glow are in a Draw GUI event (8:64) -> almost certainly routed to the
  bottom screen; fix = DS_PATCHES wrapping `draw_set_blend_mode(bm_add)\ndraw_circle_color(...` .. the
  draw_sprite_tiled_ext(sprNoise..) line in ds_world_begin()/ds_world_end() (unverified, not applied).

## v0.7 music fix (music-fix agent, 2026-10-22) — speed-ups / repeated fragments on real DSi
Files: runtime/plat_music.c, runtime/gm_builtins.c (audio_create_stream only). Built in build/nds_mfix (default make untouched).
- ROOT CAUSE (drift): the IRQ timer assumed channel period T = 0x1000000/rate = 1024 (16384 Hz), but BlocksDS' ARM7
  programs SOUNDXTMR_FREQ(n) = (-(BUS_CLOCK>>1) - (n+1)/2)/n = 1023. Timer 0.1% slower than the channel -> 1 chunk
  (512 samples) of drift every ~32 s: after ~1 min the hardware played PCM-ring slots not yet refilled (stale 250 ms-old
  audio = "repeats a fragment with errors"), then lapped the writer (jumps ahead = "speeds up"); cycle repeats ~every 4 min.
  Now T = ((BUS_CLOCK>>1) + (rate+1)/2) / rate, identical to the channel -> exact phase lock.
- Cache coherency (hardware only, melonDS has no cache): fread went straight into the 48KB ring; DSi SD/DLDI drivers
  DC_FlushRange then DMA/ARM7-write the destination while the decoder IRQ reads neighbouring ring bytes, which can pull a
  shared 32-byte line back into the ARM9 cache -> stale bytes decoded. Now fread -> private 2KB aligned bounce buffer
  (never touched by the IRQ) -> memcpy into the ring.
- Setup race: plat_music_play decoded the first 8 chunks with the timer IRQ enabled (a stale IF tick could run the IRQ
  decoder concurrently on the same state). IRQ now disabled + IF cleared during setup, re-enabled right before start;
  plat_music_stop also clears IF.
- GML: audio_create_stream returned the SAME id for the same file name; sxeasy_play = stop(cur) -> create -> play ->
  destroy(lastsong), so replaying the current song destroyed (stopped) the stream it had just started. Now a fresh id per
  call like GMS (falls back to reusing a non-playing slot when all 16 are taken).
- Already fine/unchanged: compressed-ring underrun outputs silence and resumes (no stale data); 48KB = 6 s covers room
  loads/fades (IRQ keeps decoding while the main loop blocks); SFX can't steal music channels (ARM7 only allocates
  channels with ENABLE clear; plat_music_owns guards stale SFX voices). NOT re-verified in melonDS (budget); verify a
  >2 min continuous play on hardware (previously the glitch appeared after ~1 min).

## v0.7 quickfix (quick-fix agent, 2026-10-22)
Files: runtime/gm_draw.c (gm_screen_world_begin/end, chapter_lift), runtime/gm_builtins.c (ds_world_begin/end),
runtime/plat_nds.c (hud_bg backdrop, MM_W/MM_H). No gen/ regeneration. ROMs: build/qf.nds (release), build/qf16.nds (HM_EMU16).
- Floor change: ds_world_begin no longer just forces gm_cur_world=1 under the 480x270 stretch ortho (player shrunk
  0.53x0.71 and misplaced). The FIRST ds_world_begin of an instance per step (objEffector/objEffectorHouse fade +
  scrDrawPlayer) now uses gm_screen_world_begin(): the real shown world projection (1:1, zoom anchor, rotation =
  inverse of gm_screen_to_world) translated by (view_xview, view_yview); gm_world_xf (stylus) untouched; end restores
  the previous projection. A 2nd call by the same instance in the same step (objEffectorHouse "brus" TV noise + 15px
  bars = full-screen effect) keeps the old stretch-to-screen mapping on the top screen.
  PC-verified metro (HM_GOTO=30:rmMenu,230:rmTrainstationEntrance, ENTER@330, HM_CHEAT=400:kill,420:iset:objTrain:visible:0,
  450:tp:400:176, W held 470-500 -> rmTrainstationDownstairs f490): player sprites full size in the top list during the
  whole fade, none in the HUD list. Not checked in melonDS.
- Chapter screen (objLevelTitle exists -> chapter_lift): black-blended sprites (objHouse, palms) -> rgb(22,12,32), the
  normal-blend gradient rect = colour*2 + rgb(56,28,72), subtractive vignette edge halved. Bars/text outlines stay black.
- Bottom screen: static backdrop hud_bg (indigo->purple->magenta gradient, striped sun at the bottom, scanlines,
  Bayer-dithered to 3-3-2) built once in sub_init; tiles start from it instead of memset 0. melonDS: visible under the menu.
- Minimap 80x56 -> 112x80 at (3,3) (dialogue rows start ~y100, portrait x166). Still hidden during mask selection.

## Session 00:55 (10-22) — v0.7 delivered
- ROM build/HotlineMiamiDS_v07.nds (65.8MB): chat + Output/rom_partes (UNIR_ROM.bat) + zip Output/HotlineMiamiDS_proyecto_v07.zip; sources committed to Output/HotlineMiamiDS. User Output has an old renamed Makefile -> Makefile.blocksds is current (uses arm7/arm7_hm.elf).
- Next (export review): cinematic camera framing, vanishing sprites, death soft-lock, hospital objDizzy on bottom screen (DS_PATCHES ds_world_begin/end), 30fps room-by-room, minimap/dialogue overlap with longer dialogues.

## v0.8 bugfix (BUGFIX agent, 2026-10-22) — export-review fixes
Files: runtime/gm_path.c (mp_grid), gm_draw.c (stand-in framing, gm_ds_top text width), gm_builtins.c (ds_top_begin/end),
gm_core.c (gm_btn_skip in dialog_accept, PC cheat "die"), plat_nds.c (minimap hide, SKIP button), plat_pc.c (SKIP input),
gm_lvl_c.c (janitor highlight reset), tools/gmlc.py (DS_PATCHES tagged v0.8 BUGFIX / v0.8 (user)) + gen/ regenerated.
Own builds: build/nds_fix (build/fix.nds), build/nds_fix16 (HM_EMU16, build/fix16.nds), PC harness build/pc_bf
(scratchpad bf/Makefile.pc). Default `make` sources compile.
- DECADENCE boss / enemies not pathing (HIGH): gm_path.c had 8 mp_grid slots and the GML creates a new grid at every
  level room start (scrInitPathFinding) and never destroys one -> after ~8 rooms mp_grid_create returned -1, every
  mp_grid_path failed, enemies/bosses only moved with line of sight ("boss stands still until the player is close").
  Now the oldest grid is recycled. PC: 12 level rooms entered, then House1 boss (objBoss1) paths to the player.
- Cinematic framing: the DS 1:1 projection required objPlayer/objPlayerDead; stand-in objects (objPVomit, bashes,
  executions, boss animations) removed the player -> stretch-to-fit 480x270 (camera ~1.9x farther). gm_draw_begin_frame:
  no player but an objEffector + gameplay view (w>=300) -> stays gameplay (1:1, HUD mode), anchored at the last player
  position. PC: objPVomit spawned in the metro keeps the 1:1 framing.
- STAGE CLEAR (objCheckpoint, ortho draw): was routed to the bottom screen, letters overlapping. ds_top_begin/end (new
  builtins: top screen, stretched screen mapping; text_xcomp applies inside) + drawn 2x (dsk) -> big, centred, legible
  extrusion on the top screen. Metro/alley HUD hints: [LOOK] TO AIM, [L] TO TAKE/THROW WEAPON, [R] FOR GROUND KILLS.
  "GO TO CAR!" / "CHAPTER DONE!" checked on the bottom screen (PC HUD dump).
- objDizzy (hospital): noise + additive glow and objEffectorHospital fade rects wrapped in ds_top_begin/end (dialogue,
  date text stay as before). PC: HUD list clean, noise on the top frame.
- Main menu: START GAME / CONTINUE / CHAPTER SELECT (selectionMax 2, W/S wrap, A/Enter). CONTINUE -> rmLevelSelect with
  global.dscontinue: objLevelSelect auto-selects the highest unlocked chapter (0..19) and starts it from its story
  start (intro=1); fresh save -> Prelude (rmDream1). CHAPTER SELECT = original level select. PC: fresh -> rmDream1,
  save with chapters 0-6 -> rmSequence7 (CLEAN HIT), CHAPTER SELECT -> level select screen.
- Dialogue SKIP: touch button top-right of the bottom screen (207..252 x 3..20, "SKIP >>"), only while an
  objPhoneConversation exists in gameplay; a touch starting on it never moves the cursor and runs the original skip
  (skip=30 + global-right-button event 6:51 = conversation destroyed / answering machine off). PC (input key SKIP):
  House1 boss dialogue skipped -> boss state 2 continues. melonDS (fix16.nds): button visible in the tutorial.
- Minimap hidden while dead (no objPlayer + objPlayerDead: "YOU'RE DEAD!/R TO RESTART!" fully visible) and while a
  dialogue is active (long lines never run under it).
- Janitor Q&A (objFinalDialogue): D-pad highlight resets to question 1 for every new question.
- Death soft-lock: NOT reproduced. PC harness (new HM_CHEAT "die") death + R restart works in metro (incl. after a floor
  change, twice), apartment 1, House1, SWAT, BossClub; restart path (objEffector 9:82 -> fade -> game_load /
  restart_level_fresh) and DS input ('R' only while objPlayerDead + objEffector + no objPlayer) look right. Candidate
  remaining cause: a death where objPlayerDead appears while a stand-in object later re-creates the player (both exist
  -> GML refuses the restart, also on PC). The old mp_grid exhaustion may also have made levels look "stuck".
- TENSION (ch4): NOT reproduced (LEVELS-A chain + my runs: enemies reachable, teleporter/barrier/car logic fine).
  Note objEHideM16 (behind the Upstairs tables) can only be killed by BULLETS while popped up (original design):
  the player needs a gun there. The mp_grid fix applies (ch4 is past the 8th grid).
- Not done: vanishing sprites audit, rmRewind date legibility, real-HW checks.

## v0.8 perf (perf agent, 2026-10-22) — 30 fps sweep, crowded scenes, dialogue portrait
Measured in melonDS (MELON_BIGRAM, HM_EMU16+HM_PERFLOG+HM_TESTSAVE+HM_TESTENV), own BUILDDIR build/nds_p8, ROM build/p8.nds,
nitrofs_p8/testenv.txt (hm.pak hardlink): one run visits rmTutorial, rmTrainstationDownstairs, rmApartment1Upstairs,
rmOfficeFloor2, rmPoliceHQFloor1 (39 police), rmBossClubFloor3 (21 enemies), rmMansionMainHall, rmDream1 (dialogue),
rmStore1; floors without a player get `spawn:objPlayerMouse` among the enemies (= alerted combat + death + gore).
Scratchpad p8/summ.py summarises PF lines per room (first window after entry skipped); PC sampling with scratchpad
melonp (MELON_PROF) + prof.py / p8/sfcall.py (soft-float callers). C = CPU ms per drawn frame (33.3 = 30 fps budget).
Room                     before: fps / late / C avg / max     after
- tutorial               30.1 /  9 / 20.5 / 61 (entry)          30.1 /  7 / 19.7
- metro downstairs       30.5 /  1 / 22.5 / 37                  30.5 /  0 / 19.8 / 30
- ch1 apartment upstairs 29.8 /  3 / 14.3                       30.4 /  2 / 12.1
- office floor 2         29.1 / 15 / 23.9 / 79                  29.7 /  9 / 21.0
- police HQ floor 1      27.6 / 36 / 26.9                       28.1 / 27 / 24.2
- boss club floor 3      26.8 / 51 / 31.4 (steady 28.3)         27.6 / 20 / 25.4 (steady ~25)
- mansion main hall      30.3 /  7 / 21.4 / 52                  30.5 /  0 / 19.1 / 40
- dream dialogue         HUD tiles rendered 275 -> 420 per 60 frames (portrait refresh ~1.5x faster, ~15 Hz)
- menu 19.9 -> 22.0 ms: NOT from these changes (display list 272 -> 328 ops from another agent's menu edit; same with
  -DHM_NO_SPRFAST). Soft-float share in the boss club 30.6% -> 23.4% of samples.
Changes (all exact or output-only; NO game logic is skipped anywhere, bosses / scripted objects untouched):
- gm_bg.c gm_draw_tiles_layer: called at every depth change of the draw list; it recomputed gm_view_visible_rect (~30
  soft-float ops, 2 divisions, sincos) every call. Early out when no tile is due; rect cached while the view vars are
  unchanged.
- gm.h REQ: exact integer early-out when |a|,|b| >= 1 and > 128 ulps apart (sprite ids / states / object ids no longer
  take the soft-float subtract).
- gm_builtins.c gm_sincos_deg_fx (16.16 table lookup, integer only) used by sprite_quad_fx for rotated sprites.
- gm_draw.c gm_draw_sprite_general: integer fast path (tscale 128, no mip chosen) = same trim as trim_to_bbox without
  floats (guard -DHM_NO_SPRFAST disables it). F_draw_circle_color: additive filled discs in gameplay world drawing are
  skipped on DS (plat present_op dropped them anyway).
- gm_core.c draw loop: objEnemy descendants (never "Boss" objects) with impure draw events that are > sprite extent +
  96 px outside the shown rect run their draw event with output suppressed (same as the undrawn-step side-effect pass:
  timers / angle / draw_set_* still run, only drawing calls skipped).
- plat_nds.c bottom screen: (1) rendered-tile cache: 192 x 1KB 8bpp tiles keyed by (tile, op hash), LRU; minimap /
  LOOK tiles and tiles with surface/dynamic textures never cached; (2) per-tile background snapshot (96 KB): the 16bpp
  tile after its ops preceding the first sprite/glyph op, keyed by their hash -> the portrait's striped panel (k11,
  ~2.4 ms/frame) is no longer re-rastered under the swaying portrait sprite; (3) HUD list at 30 Hz during an
  objPhoneConversation when the last frame had slack (hud_budget > 48), gameplay stays 15 Hz.
Not done / remaining misses: police HQ and boss club floor 3 still ~28 fps in melonDS during full-alert combat: logic
~10 ms (39/21 enemies, scrERandomStep/scrPatrol place_free + grid queries, scrMoveSolidOn/Off) + draw ~12 ms. Off-screen
enemy step reduction deliberately NOT implemented (coordinator: only plain non-alerted enemies could be reduced, and
patrol positions are gameplay-relevant; any step skipping changes the original behaviour). Gore caps not needed: blood
already culls (objBlood whitelist) and settled blood bakes (objGoreSurface). Late-frame spikes in combat are first-time
texture loads from the card (tex_for_frame -> pak_read, death/blood sprites). Next candidates: native scrIsSearching
(14 float compares per call), batching emit_quad state, preloading a room's enemy death sprites into the RAM cache.
Default `make` builds (verified with BUILDDIR=build/nds_p8rel -> build/p8_rel.nds); PC files compile.

## v0.9 perf-render (PERF-RENDER agent, 2026-10-22) — hitches, mask selection in hardware, minimap order
Measured in melonDS (MELON_BIGRAM, HM_EMU16+HM_PERFLOG+HM_TESTSAVE+HM_TESTENV), own BUILDDIR build/nds_pr, ROM build/pr.nds,
nitrofs_pr/ (hm.pak hardlink, music symlink, testenv.txt): rmHouse5Downstairs (TENSION: mask menu ~225 frames, then the
player is teleported into the room = full alert + death), rmHouse5Upstairs (spawned player, combat), rmPoliceHQFloor1,
rmBossClubFloor3. Scratchpad pr/run.sh <name> builds + runs + summarises (p8/summ.py); pr/sprsz.py = pak sprite sizes.
Room (drawn-frame windows)   fps before -> after | worst frame (vblanks / ms) | late frames | C avg ms
- TENSION downstairs (r42)   29.2 -> 30.1 | 13 / 214 -> 6 / 96 (that one = a 73 ms LOGIC spike on the test teleport) | 41 -> 13 | 21.9 -> 20.9
- TENSION upstairs (r43)     30.2 -> 30.5 |  6 /  95 -> 3 / 45 |  7 -> 2  | 19.2 -> 19.0
- police HQ floor 1 (r100)   29.6 -> 30.4 |  9 / 141 -> 3 / 52 | 13 -> 4  | 21.7 -> 20.4
- boss club floor 3 (r107)   29.1 -> 30.1 | 12 / 186 -> 3 / 46 | 17 -> 18 (all 3-vblank) | 23.2 -> 21.6
- mask selection (r42)       v122-125 -> v118-119 per 60 frames (= 30 fps), late 2-7 -> 0-1 per window; HUD sprite raster
  ~1.4-2.4 ms/frame -> ~0; HUD tiles 221-301 -> 121-164 per 60 frames (the rest = the name text's colour cycle).
Root causes / changes:
- HITCHES were card reads, not the 3D submit: pak FILE had a 64 KB stdio buffer and every pak_read seeks, so each small
  mid-game read (28-byte PakFrame headers on a sprite's first draw, palettes, one frame's texels) refilled 64 KB from the
  card (profile of the TENSION hitch: 10% of ALL ARM9 time in cardPolledTransfer for ~28 KB requested). gm_assets.c:
  setvbuf 4 KB. + runtime/gm_preload.c (new): on every room switch into a room with objEnemy instances, while the screen
  is black (gm_core.c hook right before plat_fade_in), the frames of enemy death / execution / gore / blood / player
  death / dropped-weapon sprites (name list in pl_match: ~270 KB card, ~1.4 MB in the 6 MB RAM cache) are pulled into the
  RAM texture cache (later entries = hash hits). Output-only; VRAM uploads keep the per-frame budget.
- Mask selection (user: "still lags"): VRAM D (texture slot 1) is lent to the sub engine as OBJ VRAM while objMaskMenu
  exists (textures in it evicted, the upper half of tex_buddy reserved, D remapped 3 vblanks later so no frame in flight
  samples it; do_uploads never touches D while lent; given back on exit). The selected mask (1.5x, rotating) = 9
  overlapping 64x64 8bpp affine double-size OBJs from one canvas rendered by raster_op once per (mask, tint, size),
  rotated/placed from the GML's own quad every frame; its 50% black shadow = the same tiles as semi-transparent OBJs with
  BLDALPHA EVA 0 / EVB 8. The colour band = tags in the bitmap shown through 32 reserved sub BG palette entries (16-step
  ramp + half-bright copy under the other masks' shadows), rewritten every vblank from the band's colours (smoother than
  the old 3-3-2 band, never torn). The two full-width subtract fades (random(4) jitter) = per-scanline REG_BLDY_SUB
  brightness decrease from an HBlank IRQ (enabled only during the menu). Reserved entries are 3-3-2 r2..5 g6..7; other
  pixels of those colours show as g5 during the menu. Everything else stays in the software HUD. Code: mo_* in plat_nds.c
  (not in HM_DEBUGCON builds). melonDS: identical look (scratchpad pr/cmp_mask.png before|after), no seams.
- Bottom screen (user): minimap tiles now draw background ops -> minimap -> GUI sprites/text (text on top of the minimap,
  legible); a minimap refresh re-renders its tiles instead of pasting over the text. HUD text reaching into the minimap
  rect narrows the minimap for that room (5 px margin, >= 56 px; reset per room).
- PERFLOG only: " H tiles" line also prints txfree<total>/<VRAM D> KB and card<reads>/<KB> per 60 frames.
Notes / not done (time box): remaining combat bursts (v4-5 for ~10 frames after the TENSION teleport) are logic ~25-37 ms +
draw ~20 ms; rendering hot spots there: sprite_quad_fx 5%, emit_quad 4%, gm_draw_frame 3.6%, gm_draw_text_ soft-float 2.3%,
sub_render 5% (profile scratchpad pr/prof2.bin + mo2.elf). GX command-list caching / per-texture batching, radix depth
sort, decal merging were NOT implemented (submit is 1-2 ms of P in these rooms; blood already bakes via objGoreSurface).
Top screen has 128 KB of texture VRAM during the mask selection (TENSION: C ~4-6 KB free, P stayed 1.3-1.6 ms, no
thrash seen); if a room's start view needed more, some top-screen sprites could drop to their fallback frame there.
Unverified on hardware: OBJ affine/blend path and HBlank BLDY (melonDS only). Default config builds (build/prrel.nds),
HM_DEBUGCON plat_nds.c compiles, PC compiles gm_preload.c/gm_assets.c.

## v0.9 perf-logic (PERF-LOGIC agent, 2026-10-22) — game-logic CPU (enemy AI, collision queries)
Files: runtime/gm_collide.c (native scrLook appended; grid query/hit-buffer changes), runtime/gm_perf_native.c
(scrMoveSolidOn/Off), runtime/gm_builtins.c (F_instance_exists), runtime/gm_perf_logic.c (new, PC state hash),
runtime/gm_core.c (1 PC-only hook line), tools/gmlc.py (NATIVE_SCRIPTS += scrLook) + gen/ regenerated.
Own builds: build/nds_pl (build/pl.nds, HM_EMU16+PERFLOG+TESTSAVE+TESTENV, nitrofs_pl/testenv.txt = House5 Down/Up
(player tp'd among the patrols / beside the teleporter), PoliceHQ1, BossClub3, Office2), build/nds_plrel (default
config, compiles), PC harness build/pc_pl (scratchpad pl/Makefile.pc GEN=.. OUT=..; pl/run.sh = same scenario).
Measured in melonDS (L = logic ms per drawn frame, C = CPU ms, 33.3 = 30 fps). "before" = tree at the start of this
session (scratchpad pl/basetree), "after" also contains PERF-RENDER's concurrent D/P work:
Room (same script)           before: fps / late / L / C avg / C max     after
- TENSION rmHouse5Downstairs  28.3 / 50 /  8.4 / 27.1 / 180            29.7 / 37 / 6.6 / 24.9 / 48 (late = D/P, player death)
- TENSION rmHouse5Upstairs    30.4 /  3 / 11.9 / 20.7 / 39             30.5 /  0 / 6.8 / 15.7 / 25 (objEHideM16 5.2 -> 1.6 ms)
- police HQ floor 1           28.3 / 19 /  8.7 / 23.7 / 143            30.4 /  3 / 6.5 / 20.1 / 51
- boss club floor 3           27.1 / 31 / 10.3 / 25.8 / 272            30.1 / 12 / 7.3 / 20.9 / 46
Changes (all exact; PC differential = identical full-state hash sequences, see below):
- NATIVE scrLook (enemy line of sight used by scrSearch/scrChaseSearch/scrMeleeSearch/scrDPatrolStep/scrESwatStep,
  objEHideM16 EVERY step, objChief/objCEO/waiters...): same solid toggles (furniture, doors test=solid, MoveSolidOff,
  soft walls, then restore), same float-accumulated sample positions and count; result = 1 if any sample blocked,
  else 2 if any sample touches glass/furniture, else 0 (= the GML's check after the loop); candidates gathered once
  per 16-sample chunk from the grid, early exit at the first blocked sample. Was ~2.2 ms per call (6 place_* per 4 px).
- Grid queries (g_query_f): instances created since the last build are appended to the dynamic list once instead of
  being walked from the list tail by every query; result buffer filled through locals with capacity reserved up front
  (Thumb global reloads per push were the top logic hotspot); place_free / scrLook solid queries drop solid==0
  candidates inside the query. Hit buffers of place_meeting / collision_line (hits[32]) no longer drop hits past 32
  (reduced to the first-in-order element) -> result independent of candidate order.
- scrMoveSolidOn/Off: instance list of the 8 toggled families cached per gm_first_gen (bumped on every create /
  destroy / (de)activation / restore). instance_exists(obj) = gm_first(obj) != dummy (same generation cache).
- Verification: PC HM_STATEHASH=N (new, gm_perf_logic.c) prints a hash of every instance's built-in fields +
  variables + all globals every N frames. Reference = gen/ without the native scrLook + runtime before the grid
  changes; 260 hashes over House5 D/U, PoliceHQ1, BossClub3, Office2 (incl. alert, deaths, gore) identical. HM_GRIDCHECK
  also runs every native scrLook against the generic per-sample place_meeting/place_free sequence: 2680 calls, 0
  mismatches; grid vs legacy 319521 checks, 0 bad.
- Activity LOD for far enemies: NOT implemented. No reduced-rate patrol is equivalent: patrol turns depend on a
  place_free 8 px ahead evaluated at every 1 px position (scrPatrol / objEnemy* wall push-out), image_index and the
  solid toggles are observable state, so every-2nd-step updates change where enemies are when the player arrives.
  The exact per-step cost was cut instead; logic is now 6.5-7.3 ms in the worst rooms (~20% of the frame).
- Remaining (logic): grid static-validation pass (gkey compare of ~400 statics once per step, ~0.3 ms), dynamic-list
  solid scan in place_free (cache misses), col_gather for gore vs walls. Remaining frame misses are D/P (texture
  loads, objEffector draw 4.5 ms in House5Downstairs) = render side. Not done: native enemy step scripts (scrEMeleeStep,
  scrPatrol, scrIsSearching) and Value fast paths; soft-float in logic is now small (bbox_at, lengthdir).

## PENDIENTE PARA LA PROXIMA SESION (pedido del usuario 10-22 07:51: "que corrija todo lo que falta")
1. VISITATION (tras la casa de Jacket) pantalla negra — verificar fix del agente v0.9 visitation; si no quedó, terminarlo.
2. Revisar la cadena completa de historia por bloqueos similares (todas las salas tras cada escena de apartamento).
3. 30 fps estables en TODO el juego (TENSION planta baja 29.7; picos al entrar en peleas; versiones nativas de scrEMeleeStep/scrPatrol/scrIsSearching; batching 3D).
4. Objetos/sprites que desaparecen (culling, VRAM, límites de polígonos).
5. Atasco al morir (no reproducido) y TENSION (no reproducido) — pedir detalles al usuario si persisten.
6. Texto de fecha de rmRewind ilegible; tarjetas de puntuación/textos grandes.
7. Faltan canciones Bridal y Lady.
8. Entrega: ROM al chat + zip + Output\HotlineMiamiDS (fuentes + rom_partes con UNIR_ROM.bat).

## v0.9 visitation fix (BUGFIX agent, 2026-10-22) — cut short by the usage budget
- VISITATIONS = rmPart (PART THREE) -> rmDream3 (also CONTINUE/ch8 start). NOT reproduced: PC harness + melonDS (build/vis9.nds, chain rmSequence8 -> ch7 -> rmBar2 -> rmInterlude -> rmPart -> rmDream3 -> dialogue -> rmSequence9) all play. rmDream3 starts ~95% dark on purpose (as on PC: lights at 0 until the player walks north to y<148; top mean 7/255 in melonDS, looks black on a DSi LCD). No handle leak (PC gdb: free handles steady at 63.6k); DS heap high-water ~0x2D5A000 by ch4 (debug run, unfinished).
- Fix (runtime/plat_nds.c plat_fatal): a fatal error/crash during a room switch happened with both screens faded to black (master brightness 16), so the error text could not be seen = "black screen". It now undoes the fade first, so the next report shows the actual message. Default config builds (build/vis9rel.nds). TODO: ask the user if walking north in the dark brings up the dialogue; if not, get the error text, and finish the heap check over a full session (scratchpad vis9/incf = debug ROM build/vis9d.nds, chain ch2-8).
9. Memoria: ~13.4MB usados al capítulo 4 en sesión larga (riesgo de quedarse sin RAM) — liberar cachés/rooms.

## v1.0 perf (PERF agent, 2026-10-22) — RAM leaks / caps (cut short by the usage budget)
Files: runtime/gm_perf_mem.c (new), gm_raster.c (TCACHE_BUDGET, gm_tcache_used), gm_rooms.c (2 hook lines + room
create path uses gm_create_fn), gm_core.c (gm_create_fn, destroy override support, PC memlog hook), gm_builtins.c
(gm_ds_live, gm_ds_list_free), gm_value.c (gm_heap_live). No gen/ or pak change. Own builds: build/nds_p10 (perf ROM
build/p10.nds, nitrofs_p10/ = hm.pak hardlink + music symlink + testenv of v0.9), build/nds_p10rel (default config,
build/p10rel.nds, builds clean), PC harness build/pc_p10 (scratchpad p10/Makefile.pc, -DHM_DSMEM = DS cache budgets).
Scratchpad p10/run.sh <name> [frames] [prof=1] builds + runs melonDS (+ sampling profile) + summary.
- Measuring RAM: PC harness HM_MEMLOG=N prints per room entry (and every N frames) live heap (mallinfo2), texture
  cache, masks, surfaces (count/KB), ds_lists, GML heap objects, instance count + 6 most numerous objects
  (HM_MEMSURF=1 lists surfaces + global.surf1..3). Chain = LEVELS-A autopilot ch2 -> ch8 (scratchpad lvla/auto_chain.txt).
- FOUND (real leaks, both in the original GML; GMS hides them in VRAM / unlimited lists):
  1. objScoreStats Create: global.surf1=surface_create(room_width,room_height) without freeing the previous one ->
     +1 room-sized surface (~380 KB RAM: 16bpp + alpha) at EVERY rmScore, never freed. By ch4 ~1.1 MB, by ch8 ~2 MB.
     Fix: Create wrapper frees the surface global.surf1 still names first (exact: the old id is unreachable anyway).
     NOTE: room-placed instances ran gm_event_fn(obj,0,0) directly (create overrides ignored for them); gm_rooms.c now
     calls gm_create_fn() (= the ev_create table incl. overrides; identical when no override; this was the only one).
  2. objSurfaceManager (made by objGoreSurface each level room) never ds_list_destroy's its surflist: one of the 256
     ds_list slots leaked per level room -> in a long session ds_list_create would return -1 (scrInstanceNearest /
     scrHearPlayer break). Fix: destroy-event wrapper frees the list after the original (gm_set_event_override now
     supports type 1).
- CAPS: RAM texture cache 6 MB -> 3.5 MB on DS (the v0.9 preload needs ~1.4 MB; chain peak use 2.3 MB on PC);
  collision masks (loaded on demand, never freed; 4.1 MB in the pak) all dropped between rooms once > 384 KB.
- Result (PC chain, DS budgets; live heap excl. texture cache at each rmChapter): before 1.7 / 2.6 / 3.1 / 3.5 /
  3.9 / 4.4 MB (ch2..ch8 titles, +~0.5 MB per chapter, unbounded); after 1.7 / 2.2 / 2.3 / 2.3 / 2.3 / 2.4 MB (flat). DS estimate: the debug run
  of v0.9 reached sbrk 0x2D5A000 (13.4 MB incl. 3.5 MB code+bss) by ch4 with 6 MB cache + ~1.1 MB leaked surfaces;
  now ~-3.6 MB at ch4 (~9.8 MB) and no growth afterwards (not re-measured on the DS debug ROM: budget).
  Room sequence + frame numbers of the 22000-frame chain identical before/after (no gameplay effect).
- melonDS perf ROM (same v0.9 testenv, fps / late frames / C avg / C max ms), v0.9 -> v1.0 (3.5 MB cache, no hitch
  regression from the smaller cache): TENSION down 30.1/13/20.9/96 -> 30.1/14/20.6/88; TENSION up 30.5/2/19.0/45 ->
  30.5/1/18.4/35; police HQ1 30.4/4/20.4/52 -> 30.5/1/19.9/50; boss club 3 30.1/18/21.6/46 -> 30.1/16/20.8/50.
- Corpses / blood: already baked by the native objGoreSurface (gm_native.c bake_inst: objDeadBody / objBodyPart /
  blood / shells / debris once done=1, as the PC bodysurf); census in the big rooms after full-alert combat shows no
  gore accumulation (objBloodSplat peaks ~11, then baked). Nothing added.
- Census of the big rooms (PC): instances are mostly static walls + objWallShadow (BossClub3: 444 inst, 174 shadows +
  ~170 walls; House5Down 342/124; PoliceHQ1 329/104). melonDS OD: objEffector draw 1.3 ms, WallShadow 0.5-0.8 ms.
- NOT done (budget): lighting simplification, static wall/shadow quad caching or baking (shadows sit at wall depth+1,
  above corpses: baking them into BG3 would put corpses over shadows), per-instance var storage, 3D batching,
  VRAM fairness. Next candidates: cache the DrawOps of static default-draw instances (walls/shadows) per view
  position, objEffector draw (1.3 ms), worst-frame combat bursts (logic 25-37 ms + first texture loads).

## v1.0 dialogue hw (BOTTOM-SCREEN agent, 2026-10-22) — dialogue portrait as sub-engine OBJs + panel / text palette tags
Measured in melonDS (MELON_BIGRAM, HM_EMU16+PERFLOG+TESTSAVE+TESTENV), own BUILDDIR build/nds_dlg, ROM build/dlg.nds,
nitrofs_dlg/testenv.txt: tutorial hobo dialogue (rmTutorial) + Jacket's answering machine (rmSequence1: tp 260,170, MY:10,
MB2, MB1 to advance). Scratchpad dlg/run.sh <name> [frames] [dump_every]; before/after sheets dlg/base_sheet.png,
dlg/hw3_sheet.png (16 frames in a row, face always whole), dlg/hw3_phone.png, dlg/cmp_dlg.png.
- Done: the portrait (objEffector*: shadow draw_sprite_ext(.., c_black, 0.5) + the same frame in white, swaying by
  lengthdir_x(4, global.dir*1.67)) is drawn by the sub engine while an objPhoneConversation exists: same VRAM D lending
  / 9 x 64x64 8bpp affine double-size OBJ pieces / semi-transparent shadow (EVB 8) as the v0.9 mask menu (mo_dlg = 1 selects
  dialogue mode: no band / fade / palette remap, conversion = normal 3-3-2 path). Face rendered into the OBJ tiles only
  when (sprite, frame, size) changes (PERFLOG " dlgimg": 18 per 60 frames on the hobo's animated face, 0 for the phone),
  tiles built in RAM and uploaded at the start of the next vblank (old image kept visible meanwhile = no tearing);
  rotation / position / sub-pixel sway from the newest HUD list EVERY frame (true 30 fps, no longer tied to the tile
  budget). Face + shadow ops are left out of the tile hashes. dlg_classify falls back to software if a later op (text)
  or the SKIP / LOOK button overlaps the face. Code: dlg_classify / mo_dlg / mo_upload_pend in plat_nds.c (MO_ON only).
- Result: sprite raster on the bottom screen during the tutorial dialogue k1 1.5 -> 0.5 ms per frame; face now moves
  at 30 fps in melonDS (before: ~15 Hz, re-rastered). Same look (3-3-2 face pixels, shadow = background/2 by hardware).
  The phone dialogue and the slide-out / VRAM D handback (minimap returns after the call) checked visually.
- Panel + text via palette tags (same session, second pass): objEffector's 2 draw_triangle_color (top vertices
  phonecolor1, bottom phonecolor2: colour depends on y only, dl_panel_tri) are drawn once as tag 0 (mo_res[0]); the
  HBlank IRQ (mo_hbl) writes that entry per scanline from dl_pal[] = 3-3-2-quantized lerp(c1, c2, y) of the newest HUD
  list. The 2 dialogue text layers (first two distinct font colours = textcolor1 / textcolor2) are drawn once as tags
  1 + 4*layer + level (level = glyph palette brightness, 3 = white), entries rewritten every vblank with tint_build's
  formula (exact for the white pixel font). dl_raster_tag: save tile region, zero it (bit 15 clear), raster the op in
  white, written pixels -> tag. Tag ops hash without colours (salted). A tile where an op that reads the destination
  (dl_op_safe = 0) lies over a tag after it draws the tag ops normally (colour in its hash). Conversion = the v0.9
  mo path (tags -> mo_res[], genuine 3-3-2 colours r2..5 g6..7 shown as g5 in the bitmap during dialogues; the face
  OBJs use the sprite palette and are unaffected). SKIP / LOOK button pixels now keep bit 15 set.
- Results (melonDS, steady dialogue windows): H tiles per 60 frames: tutorial 358-420 -> 0, answering machine 360 -> 0
  (a new message line re-renders ~50-60 tiles once); k11 (triangles) 3-3.7 ms/frame -> 0; S 7.6/11.8 -> 8.3 (tutorial)
  and 8.4 -> 6.1 ms (phone), the rest is the per-frame hash pass over ~250 HUD ops (+ dl classification); C 18.8-23.6 ->
  19.9 / 17.0 ms, 30 fps, late 0. Look checked against the baseline (scratchpad dlg/hw4_cmp.png: base vs hw4 at the same
  frames + phone dialogue + after the call: minimap / backdrop palette restored). Panel bands are the same 3-3-2 levels;
  gradient and text colours now change every frame instead of at the tile throughput.
- Remaining: the hash pass itself (~5 ms of S in dialogues: hud_hash_op over ~100-byte ops, tag ops hashed twice) could
  be skipped when gm_dl_hud is byte-identical apart from colours; HUD list still at 30 Hz only when hud_budget > 48.
- Unverified on hardware (melonDS only), like the v0.9 mask OBJ path. Top screen has 128 KB texture VRAM during dialogues
  (tutorial: fine, txfree 7 KB). Default config builds (build/dlg_rel.nds); HM_DEBUGCON plat_nds.c compiles.

## v1.0 perf, part 2 (PERF agent, 2026-10-22) — combat hitches: room sprite preload
Files: runtime/gm_preload.c (room-instance preload, guard -DHM_NO_ROOMPRELOAD), gm_perf_mem.c (PC memlog prints pak
reads). Default config builds (build/p10rel.nds).
- Profile (melonDS sampling, scratchpad p10/prof.bin, prof_a/b.txt): boss club floor 3 fight = soft-float 21.5% (top
  callers: gm_raster raster_quad setup 3.3% = bottom-screen glyph/HUD quads, gm_draw_sprite_general 2.1%,
  gm_draw_text_ 1.5%, lengthdir 1.9%), sprite_quad_fx 7%, emit_quad 5.6%, sub_render 6.5%, compute_skips 2.6% (runs
  every gameplay frame once any layered copy is found), card reads 1.3% concentrated in the late frames; TENSION
  window also had 6% card + 7.4% gm_frame_data miss scans, but those are the restart preload on a black screen.
- Mid-room card reads came from sprites first seen when the camera reached a new area or an enemy switched
  animation (furniture, doors, walk/attack frames). gm_preload_room (runs on the black screen of each switch into a
  room with enemies) now also pulls in every frame (<=64 per sprite, <=64 KB each) of the sprites of all instances in
  the room, after the v0.9 death/gore list, stopping at 2.75 MB of the 3.5 MB RAM cache (the death set is never
  evicted by it). ~+190 KB card read per room switch, during the fade.
- melonDS (same testenv; fps / late frames / C avg / C max ms; gameplay card reads count/KB): v1.0 part 1 -> part 2
  TENSION down 30.1/14/20.6/88 (119/49K) -> 30.2/10/20.2/74 (82/45K); TENSION up 30.5/1/18.4/35 (25/27K) ->
  30.5/0/18.1/27 (15/14K); police HQ1 30.5/1/19.9/50 (51/23K) -> 30.4/3/20.4/60 (27/5K: the extra late frames
  are run-to-run variation of the scripted death, card KB -78%); boss club 3 30.1/16/20.8/50 (111/33K) ->
  30.5/2/20.4/41 (62/26K).
- NOT done (budget): static wall/shadow quad cache (the view rotates every frame, so screen-space quads cannot be
  reused; saving would only be the GML draw-event call: est. <0.4 ms), objEffector draw (1.3 ms: score/HUD text),
  same-texture batching, compute_skips in gameplay (plat_nds.c, dialogue agent editing there), lighting (only
  tutorial/dream rooms use it, not the big levels), fixed-point raster_quad setup for axis-aligned HUD quads.

## v1.0 perf, part 3 (PERF agent, 2026-10-22) — integer raster path for bottom-screen text/HUD
File: runtime/gm_raster.c (raster_axis_int + f_int; guard -DHM_NO_RASTINT). Default config builds (build/p10rel.nds).
- raster_quad: axis-aligned textured quads with uniform colour on whole-pixel corners sampling whole texels at exactly
  1:1 or 2x (bottom-screen pixel text, HUD sprites, mask menu text) skip the ~25 soft-float ops + division of the
  generic setup; u/v stepped in integers (sample points at texel centres/quarters, so texel indices equal the float
  path). Verified pixel-identical on PC: 127 top frames + 127 HM_HUDDUMP bottom-screen frames of the TENSION /
  police / boss-club scenario, with vs without -DHM_NO_RASTINT: 0 differing files.
- melonDS (same testenv, part 2 -> part 3; S = HUD raster ms/frame, H = HUD tiles rendered per 60 frames):
  TENSION down S 4.0 -> 3.6, C avg 20.2 -> 19.8; TENSION up S 4.2 -> 3.3, C 18.1 -> 17.2; police HQ1 S 4.0 -> 3.3,
  C 20.4 -> 19.4 (max 60 -> 39); boss club 3: H 178 -> 344 (bottom screen now keeps up: the time-sliced HUD
  budget gets twice the tiles done; S 2.2 -> 3.3, C 20.4 -> 21.6, 30.4 fps, late 5). Top-screen work unchanged.
- Not done (budget): fixed-point DrawOp (sprite_quad_fx builds 16.16 then converts to float, plat_nds converts
  back), compute_skips caching, objEffector draw, Value/logic fast paths (would need the state-hash check).

## v1.1 dialogue atomic (BOTTOM-SCREEN agent, 2026-10-22) — real-DSi report: face first, panel/text later, laggy
Cause (reproduced in melonDS by looking at every 2nd frame of the dialogue start, scratchpad dlg/hw6..hw8_start.png):
(1) the bitmap was updated tile by tile directly in VRAM under the per-frame budget (48/112 scanlines), so a new
dialogue / line / the slide-in (phonex / blackx change the panel + bars geometry every frame for ~0.6 s) was visible
half-built for several frames (more on a slower real DSi); (2) the face OBJs were placed from the NEWEST HUD list while
the bitmap showed an older one -> face ahead of its panel; (3) during the 3-vblank VRAM D hand-over the old sliced path
ran (one torn frame).
Fixes (plat_nds.c, all in dialogue mode = an objPhoneConversation exists, mo_dlg):
- Off-screen screen copy dl_shadow (48 KB, malloc once): tiles (rendered or from the tile cache) are written there;
  when no tile is pending the whole copy goes to VRAM at the start of the next sub_render (right after the vblank,
  CPU 32-bit copy). Active from the first dialogue frame, also before VRAM D is lent (state 0/1). PERFLOG "flips".
- First build after the dialogue starts / after the OBJ path engages (dl_shown = 0) is NOT time-sliced (all 48 tiles in
  one go). Later builds are sliced again (a fading level title over the call cannot use tags; unsliced it cost 26 fps)
  but still flipped only when complete -> never a half-built panel / text.
- Face OBJs hidden until the first complete flip, then placed from the face ops of the list whose tiles are on screen
  (dl_fstage -> dl_fcur at the flip / when that list is fully shown), so face, panel and text always match.
- Results (melonDS): tutorial + answering machine 30.3-30.4 fps, late 2 per window, steady dialogue 0 rendered tiles
  (5-6 cheap flips / 60 frames from cache hits); slide-in frames all complete; face appears together with the panel.
- NOT done (time box): HBlank DMA instead of the per-scanline IRQ (mo_hbl writes the panel entry; DMA 0 is the main
  backdrop, DMA 1 looked free: table must be double-buffered + DC_FlushRange, set up in vblank_handler); in-level
  dialogues other than the tutorial (objBossPhone etc.) not run. Still unverified on a real DSi.
Default config builds (build/dlg_rel.nds); HM_DEBUGCON plat_nds.c compiles.

## v1.2 perf (PERF agent, 2026-10-22) — exact trig memo + six-room re-measure
File: runtime/gm_builtins.c (gm_sincos_deg: 8-entry memo keyed by the exact float bits of the angle; guard
-DHM_NO_TRIGMEMO). nitrofs_p10/testenv.txt now also visits rmTutorial (3400) and rmTrainstationDownstairs (4100);
run 9600 frames (scratchpad p10/run.sh v12 9600). Default config builds (build/p10rel.nds).
- gm_sincos_deg (lengthdir_x/y, motion_add, sprite rotation float path) is a pure function: the memo returns the
  bit-identical result. Verified with HM_STATEHASH=10 on PC over House5 Down/Up, PoliceHQ1, BossClub3 incl. alert,
  deaths, gore: 340 hashes identical with vs without the memo.
- melonDS, all v1.0-v1.2 changes (fps / late frames / L logic / C avg / C max ms):
  TENSION down 30.2 / 12 / 6.2 / 19.8 / 85 (max = the scripted teleport into full alert); TENSION up 30.5 / 0 / 4.6 /
  17.2 / 29; police HQ1 30.3 / 8 / 6.2 / 19.5 / 39; boss club 3 30.5 / 2 / 6.8 / 21.3 / 37; tutorial 30.5 / 1 / 3.5 /
  19.5 / 43; metro downstairs 30.5 / 0 / 2.7 / 13.3 / 21; menu 30.5 / 0 / 7.1 / 21.2 / 29.
  Session start (v0.9) for comparison: TENSION down 30.1/13/20.9/96, up 30.5/2/19.0/45, police 30.4/4/20.4/52,
  boss club 30.1/18/21.6/46.
- Evaluated, not done (no safe win in the time box): compute_skips caching (the world op list changes every frame:
  view rotation/sway), fixed-point DrawOp end to end (touches DrawOp users in gm_draw/gm_raster/plat_nds; next big
  render step), objEffector draw (scrScoreDrawStory = score/combo logic, cannot be skipped), point_direction memo
  (inputs change every step, low hit rate).

## v1.3 render (PERF-RENDER-2 agent, 2026-10-22) — GPU static layers + dynamic 30/60 fps
Files: runtime/gm_wq.c (new), gm_core.c (draw-frame collection/draw loop hooks), gm_draw.c (gm_wq_camera), gm_draw.h
(OP_STATIC = 5), gm_rooms.c (gm_room_epoch++ in enter_room / load), plat_nds.c (plat_wq_tex, OP_STATIC in present_op,
dynamic frame rate in plat_frame_wait, plat_lines, plat_ticks_ms), main.c (1 or 2 steps per drawn frame).
Own builds: build/nds_r2 (perf ROM build/r2.nds = HM_EMU16+PERFLOG+TESTSAVE+TESTENV, nitrofs_p10 testenv of v1.2),
build/nds_r2rel (default config, build/r2rel.nds, builds clean). Scratchpad r2/run.sh <name> [frames] [prof] (as p10).
PC harness: gm_wq.c compiles to stubs (static layers are DS-only; the PC software raster is unchanged).
- Static layers (gm_wq.c): room-placed instances (serial <= tail serial at room entry) whose draw is the default
  draw_self or objWall's draw_sprite_ext(own state), DF_CULL, above the floor key, plain sprite frame (tscale 128, no mip
  pick, <= 64 KB), not moving / animating = "static records" (BossClub3: ~406 of ~445 instances, incl. walls,
  objWallShadow, furniture). The draw collection loop bit-compares each record's drawn state (x, y, scales, angle,
  alpha, blend, sprite, image_index, depth) instead of culling/sorting/running its draw event; a change -> record dropped,
  the instance is dynamic for the rest of the room (Inst.pad2[1]), layer rebuilt. Inst.room_cell (unused before) = record
  index + 1. Records not visited in a frame (destroyed / invisible / deactivated) are dropped. Reset on gm_room_epoch
  change (room entry, restart, load) but not while rmPause replays the frozen frame.
- Records of one depth = a layer, emitted at its place in the depth order as ONE OP_STATIC op (layer index + cache gen +
  the 16.16 world camera + cull rect in the op, so the pause's frozen replay works). Same-depth dynamic instances are
  drawn AFTER the static layer (the only order difference vs per-instance drawing; created-later instances were after
  anyway). Unusual draw state at that point (blend / fog left set, suppressed, surface target) -> exact fallback: the
  records' normal draw events.
- GX side: per layer, 128 px chunks (records sorted by cell, then instance order) hold packed GX command lists
  (POLY_FORMAT/TEXIMAGE_PARAM/PLTT_BASE/BEGIN only on state change, COLOR, 4x TEXCOORD+VTX_16) in WORLD quarter pixels
  relative to the chunk origin; per visible chunk the modelview 4x3 = camera rotation (16.16 -> 20.12) + translation
  4*(M*origin + t) + 2 (half-pixel bias = the CPU path's round-to-pixel; the rasterizer truncates) + z0; words copied
  to GFX_FIFO by the CPU (DMA 0 is the backdrop HBlank DMA). Vertex z = rank of the record in its layer (instance
  order) -> opaque overlap order exact regardless of chunk order; pz advances by the layer's record count. Translucent
  quads get POLY_ID 1 + rank%62. Lists are rebuilt only when a texture's VRAM slot/param changed (<=12 distinct frames
  per chunk tracked, else rebuilt every frame) or a texture is still missing; pause tint/alpha builds a temp list.
  Vertex RAM budget counted per chunk (4 or 8 per quad). Visual check (melonDS, same frames, scratchpad r2/cmp_*.png /
  d_*.png): walls / shadows / furniture aligned with the BG3 floor, no seams; frame-exact A/B is not possible because
  run timing changes the camera sway / combat (dynamic sprites differ too).
- Dynamic frame rate (plat_frame_wait): est = scanlines from the mark before the drawn logic step to the frame wait
  (step + draw + 3D submit) + min(uploads/sub screen after the vblank, 48). 30 -> 60 fps after fr_need consecutive
  frames with est <= 220 lines (~14 ms of 16.7); 60 -> 30 when 2 of the last 8 frames had est > 250 or missed their
  vblank; a drop within 120 frames of entering doubles fr_need (45 .. 720), 300 frames at 60 reset it to 45. 60 fps =
  1 logic step per drawn frame (logic stays 60 Hz; late frames still catch up to 4 steps), sub-screen budget 40 lines,
  HUD list still every 2nd drawn frame. Swap at vblank as before (no tearing). gm_fps30_forced = 1 keeps 30.
  plat_ticks_ms (GML current_time) now from vbl_count*500/60 = the old 30 fps frame_no*1000/60, rate independent.
  NOTE: plat_frame_no() counts DRAWN frames, so HM_GOTO frame schedules (testenv) run faster in 60 fps rooms.
- PERFLOG: " H f60:<frames at 60 fps> est<avg est lines>/<avg drawn-step lines> ..." per 60 drawn frames.
- melonDS results (same v1.2 testenv, 9600 frames; fps / late frames / C avg ms per drawn frame; at 60 fps C is for
  ONE logic step + draw, so it is not comparable to the 30 fps 2-step numbers). v1.2 -> static layers only (wq1) ->
  + dynamic fps (wq4; wq3 = same without the flap backoff):
  TENSION down  30.2/12/19.8 -> 30.2/6/18.2 -> 39.9-41.3 fps (60 fps once the post-teleport combat settles)
  TENSION up    30.5/0/17.2  -> 30.5/0/15.9 -> 55.4-55.9 fps (60 after the room-entry window)
  police HQ1    30.3/8/19.5  -> 30.5/1/18.1 -> 31.3-40.1 fps (mostly 30 in combat; 60 windows when quiet)
  boss club 3   30.5/2/21.3  -> 30.5/2/19.2 -> 30.5 fps (stays 30: est ~250-270 lines)
  tutorial      30.5/1/19.5  -> 30.5/0/17.3 -> 48.8 fps (wq3); wq4 30.4/late 14 with S 12.7 ms from the DIALOGUE
                agent's concurrent bottom-screen work-in-progress (new " dt.." instrumentation; ignores hud_budget)
  metro down    30.5/0/13.3  -> 30.5/0/11.5 -> 40.8-60.9 fps (60 steady)
  D (draw incl. submit) drops 1.3-2.4 ms per frame from the static layers (boss club 10.9 -> 8.8, metro 10.1 -> 8.3);
  display-list ops in boss club ~250 -> 55-72 per frame (406 static records). Room entry frames carry the one-time
  layer/GX build (~+20 ms on the first drawn frame, during the fade-in).
- NOT done (time box): fixed-point DrawOp for dynamic sprites (task 2: sprite_quad_fx still converts 16.16 -> float ->
  pfx16 in emit_quad), per-frame-image UV tables, DMA replay. Remaining cost in the worst rooms (boss club, per drawn
  frame at 30 fps): L 6.7 (2 steps), dynamic draw events ~5 ms (objEffector 1.3, enemies, player), present 2 ms,
  sub screen 3.3 ms -> a 60 fps frame there needs ~16-17 ms; next steps = fixed-point DrawOp end to end + skipping
  compute_skips/hash work in gameplay, enemy draw events natively. Real-HW unverified: GX packed lists / modelview
  path and the 60 fps pacing are melonDS-only (melonDS is optimistic: on the real DSi 60 fps will engage less often;
  the hysteresis falls back to 30 by itself when frames miss their vblank).

## v1.3 logic (PERF-LOGIC-2 agent, 2026-10-22) — profile of game-logic CPU + exact runtime wins (time-boxed)
Files: runtime/gm.h (Inst field order), runtime/gm_core.c (32-byte aligned Inst alloc, gm_set_direction fast path),
runtime/gm_collide.c (grid_free full-mask accept, integer shape_fx, empty-family collision skip), runtime/gm_perf_logic.c
(state hash over an explicit field list). No gmlc / gen/ / pak change (gen must be RECOMPILED: Inst layout changed).
Own builds: build/nds_l2 (perf ROM scratchpad l2/new1.nds), build/nds_l2rel (default config). Scratchpad l2/: run.sh
<name> [frames] [prof=1] (melonDS, nitrofs_l2 = copy of the p10 testenv), runx.sh (XD=extra defines), pcrun.sh <hmpc>
<name> [env] (PC HM_STATEHASH=10, 520 hashes over House5 D/U, PoliceHQ1, BossClub3, Office2), basetree/ = tree at session
start, lprof.py / flatw.py / lcall.py / pchist.py (sampling-profile views: logic-only flat, soft-float callers, PC
histogram inside one function -> objdump).
- PROFILE (melonDS, boss club 3 / police HQ1, per drawn frame = 2 logic steps at 30 fps):
  * per-function inclusive (-DHM_PHASEPROF=4, FN: lines, top list raised to 45 in scratchpad l2/ptree only):
    place_free 2.06 ms / 55 calls (~5000 cycles per call!) is the largest logic item; then objEnemyMelee step 1.3
    (scrEMeleeStep 0.9, scrPatrol 0.64), objEnemyPatrol 0.74, objPlayerDead step 0.9 in police HQ, scrIsSearching.
    Draw-side (not mine): objEffector draw 1.56 (scrScoreDrawStory 1.32 = score/combo text), objWall draw 1.1.
  * inside place_free: g_query_f ~half = the per-step static validation (gkey compare of ~400 statics: 3 cache lines
    per Inst), the rest = the solid scan of the ~40-60 dynamic entries (one cache miss each); then bbox_cached / make_shape
    / shape_fx soft-float (bbox_at fadd, shape_fx ~20 soft-float ops per shape).
  * gm_step's own flat time (5.5% of all samples) = the inlined instance walks (remember_and_animate, update_positions,
    alarms over ~440 instances) AND, in HM_TESTENV ROMs only, the HM_CHEAT/HM_GOTO string scan every step (strchr 2.7%
    of all samples): perf ROM L values are inflated by ~1 ms vs release builds.
  * dynamic list census (PC, gm_collide GBUILD instrumentation in scratchpad l2/itree): after the first rebuild walls
    are static; dynamic = enemies + doors + shards/debris (Office2: 69 objShard), 29-112 entries.
  * PC gprof call counts (scratchpad l2/pg): ~390 VGET + 120 VSLOT per frame, 19 place_free, 26 grid queries, 52
    MoveSolidOn/Off -> variable access / Value arithmetic are NOT the bottleneck (<2% of logic samples each);
    collision queries + cache misses over instance walks are.
- CHANGES (all exact):
  * Inst layout: line 0 = list/state + x,y,xprevious,yprevious; line 1 = image_index/speed, sprite/mask, scales, angle,
    solid (= all grid/bbox key inputs + the place_free solid flag); line 2 = hspeed..path_posprev, visible; Inst
    allocated 32-byte aligned (aligned_alloc + memset). Grid validation touches 2 lines instead of 3-4, the solid scan
    and the anim / position walks fewer lines. ser_inst/deser_inst copy the raw struct (layout-agnostic).
  * grid_free: when the caller's mask and the candidate's mask are both full rectangles and unrotated, a bbox overlap
    is a hit (exactly what shapes_collide returns after the same test) -> no make_shape for wall hits.
  * shape_fx: unrotated, unscaled shapes get the 16.16 affine map in integers (the float formulas produce exactly
    these whole numbers).
  * gm_set_direction: fmodf only for |v| >= 720 (v, v-360 (Sterbenz-exact) or v+360 otherwise; -0.0 preserved).
  * gm_handle_collisions: collision entries whose target family has no instance are skipped (was a walk over the
    family's descendant lists for every enemy vs objBullet every step).
  * HM_STATEHASH: hashes an explicit list of builtin fields (independent of the struct layout).
- VERIFIED: PC HM_STATEHASH=10, 520 hashes identical to the session-start tree (basetree + the new hash function);
  HM_GRIDCHECK=1: grid vs legacy 319521 checks 0 bad, looks 2680/0, lines 0 bad; shapes 39 fixed-vs-float mismatches
  = the same 39 in the reference (pre-existing since the v0.6 16.16 shape test, rotated masks), not from this change.
- MEASURED (melonDS, same testenv; the RENDER agent's concurrent v1.3 60-fps mode changes steps per drawn frame, so
  compare L per LOGIC STEP = L x fps / 60): TENSION down 3.12 -> 3.06 ms/step, TENSION up 2.34 -> 2.33, police HQ1
  3.13 -> 3.01, boss club 3 3.55 -> 3.41 (-2..-4%; the frame-level numbers in l2/new1.sum also contain RENDER's work:
  C avg 19.8/17.2/19.5/21.6 -> 16.0/12.7/15.9/18.8 ms, 40/56/40/30.5 fps).
- NOT DONE (time box) / next steps, in expected-yield order:
  1. Grid static validation without the per-step walk: a write barrier from gmlc (stores to x/y/sprite_index/
     mask_index/image_xscale/yscale/angle of an instance whose object is not "movable" set a dirty flag) + the few
     runtime writers (gm_rooms, natives) -> ~0.3 ms/step. Needs a gmlc regen + audit of every C writer.
  2. Dynamic-entry bboxes per step for place_free (enemies move only in their own step): cache keyed by the bbox
     inputs like bbox_cached, kept in a compact array next to g_dyn (no Inst touch for the ~40 non-solid entries).
  3. Native scrIsSearching / scrEnemyIsAttacking / scrPatrol / scrEMeleeStep via gmlc NATIVE_SCRIPTS (needs gen regen;
     scrIsSearching = 14 REQ per call, cheap but called ~24x/step).
  4. Fixed slots for hot instance vars and integer Value fast paths: measured low value (VGET/VSLOT ~1.3% of logic).
  5. TESTENV-only: parse HM_CHEAT once (makes perf-ROM L numbers representative).

## v1.3 dialogue tiles (DIALOGUE-2 agent, 2026-10-22) — dialogue screen in hardware layers, no tile rasterisation
Real-DSi v1.3 report: bottom-screen dialogue still slow to appear (v1.1 = off-screen software build of ~50-60 HUD tiles
per new line + the whole panel/text on the first frame). Code: dt_* block in plat_nds.c after mo_vblank (MO_ON builds,
guard -DHM_NO_DLGTILES), hooks in sub_render (first thing after mo_vblank), vblank_handler (dt_arm), plat_init (backdrop
tiles built at boot), mo_place (OBJ priority 1 while tiles show), mo_frame (face image cache + immediate upload).
Measured: own BUILDDIR build/nds_d2p, ROM build/d2.nds, nitrofs_d2/testenv.txt (= nitrofs_dlg: tutorial hobo, answering
machine, rmDream1 rooster dialogue); scratchpad d2/run.sh <name> [frames] [dump_every]; sheets d2/t7_start.png
(tutorial start, answering machine, newer lines), d2/t7_dream.png, d2/t8_end.png (dream dialogue ended with SKIP hold).
- When an objPhoneConversation exists, VRAM D is lent (mo_state 3) and the NEWEST HUD list contains only dialogue ops
  (dt_classify: panel triangles, opaque sprites before the bars, black full-width bars, face + shadow pair, opaque
  glyphs in <= 2 colours; radial / scanline / black add-sub ops ignored as before), the sub engine switches from the 8bpp
  bitmap (mode 5) to mode 0 tiled layers in the same 48 KB of VRAM H+I (layout: 8bpp tiles 0x0000 [0 = transparent,
  backdrop ~60 tiles, then BG2 pool < 384], maps 0x6000/6800/7000/7800 = BG3/BG2/BG0/BG1, 4bpp tiles 0x8000 [1..255 BG1,
  256..510 BG0]):
  BG3 prio 3 = hud_bg backdrop as deduplicated 8bpp tiles (3-3-2 index 0 -> reserved entry 127 = black);
  panel = window 0 per scanline (HBlank DMA 1 -> WIN0H, x1 = left edge, x2 = 0) where BG3 is off and the backdrop colour
  shows, written per scanline by HBlank DMA 2 from dl_pal (same 3-3-2 lerp as v1.0). The v1.0 HBlank IRQ is disabled.
  Tables double-buffered + DC_FlushRange, re-armed in vblank_handler and right after building when still in the vblank;
  BG2 prio 2 = sprPhoneLine cord (re-rastered only when the op changes = slide-in frames; a few dozen 8x8 cells);
  black bars = 64x64 black OBJs (OAM 18.., prio 1, tile 320 in VRAM D) -> cover backdrop / panel / cord, under text;
  face + shadow = the v1.0 affine OBJs (prio 1); built face images cached (16 x 36 KB, LRU) -> animated portraits
  re-raster only on a frame's first appearance; in tile mode the new image is uploaded at once (same frame);
  BG1 prio 0 = textcolor1 layer + SKIP / LOOK buttons, BG0 prio 0 = textcolor2 layer, 4bpp. Glyph levels (exact
  raster_op output, 4 brightness levels like dl_raster_tag) cached per (font, mip, uv, size, sub-pixel offset) (128 x
  1 KB); a layer is composed relative to its first glyph, so textcolor2's whole-pixel sway is only a BG0 scroll; a new
  line = blit of cached glyphs + upload of its tiles and map. Colours: bank 5 entries 89..92 / 93,94,95,88 (dl_palettes
  writes them every frame), buttons bank 7 121..126. Text is above the face (BG prio 0 vs OBJ prio 1), so text/buttons
  over the portrait no longer force the software path.
- Entry only inside the vblank (else the bitmap would show tile data for some lines); while VRAM D is being handed over
  (mo_state 1, <= 3 frames) the old screen is kept and NO software dialogue build runs; then face, panel, bars and text
  appear in the same frame (sheet t7_start: frame 625 panel+bars+cord+SKIP, face/text follow the GML's own slide-in).
- Anything else in the list (the fading date / level title, score, fades), pool overflow, end of the dialogue -> back
  to the v1.1 path: dt_leave restores mode 5 with BG3 hidden, the bitmap is rebuilt off-screen unsliced (dt_rebuild
  forces the dl_shadow path) and flipped + BG3 shown at the next sub_render.
- Results (melonDS, PERFLOG " H ... dtN/T/X max t0..t4 fbN": tile frames / layer recomposes / cord rebuilds, max dt ms*100,
  per-stage ms*100, face builds): software HUD tiles per dialogue start 41 -> 0; steady dialogue S (bottom screen CPU)
  tutorial 7.7-8.3 (v1.1/v1.2 software path) -> 1.8 ms avg / 3.6 max, answering machine 1.7 / 1.9,
  dream 1.3 / 1.4; the game now holds 60 fps in these dialogues (f60:60, v59 per 60 frames). Stage costs in steady
  frames: text check 0.04-0.08 ms, mo_frame (face OBJ placement soft-float + dl_palettes) 0.8-1.1, panel table 0.04,
  classification ~0.4. First dialogue frame ever ~21 ms (first glyph rasters + face image builds; caches persist).
- Portrait OBJ line budget (follow-up, same session): melonDS does not model the per-scanline OBJ render limit (GBATEK
  ~1210 cycles; affine OBJ = 2 x box width + 10). v1.0's face = 9 + 9 (shadow) double-size 64x64 affine pieces = up to
  ~4788 cycles on a line -> on a DSi parts of the portrait could vanish. Dialogue portraits (mo_dlg) now use pieces
  fitted to the face's bounding box in the canvas (mo_build_image computes MoMeta = piece origins, switched together
  with the uploaded tiles, cached with the face image): non-double-size affine, 32x64 "tall" pieces on a 24 x 56 grid
  (4 px overlap per side >= the <= 4 degree sway's corner displacement, ~2 px) when <= 9 pieces, else 64x64 on 56 x 56.
  PERFLOG " oc" = max OBJ cycles on any scanline incl. the bar OBJs: hobo 888, phone 774, dream horse 592 (was ~4788).
  Look checked against the previous build (scratchpad d2/z_face.png: no seams; pixel differences = sway / animation
  phase). The mask menu keeps the 3x3 double-size layout (unchanged).
- Known / unverified: (1) melonDS only. (2) melonDS shows a 2-line periodic seam in the panel colour on the answering-machine panel (rows 83/84, colour step
  line) — probably emulator timing of two HBlank DMAs; not seen in the tutorial / dream. (3) When the first text of the
  very first dialogue needs new glyph rasters late in the frame, that one frame shows the text map half-updated.
  (4) The answering-machine test overlaps the rmSequence1 date text (translucent glyphs) -> v1.1 path until it fades
  (normal play reaches the machine later). (5) DMA channels 1 + 2 assumed free (0 = main backdrop; nothing else uses
  DMA in the runtime). Default config builds (build/d2rel.nds), TARGET=debug (HM_DEBUGCON) builds.

## v1.5 CODEGEN (CODEGEN agent, 2026-10-28) — Makefile / ITCM, no source change
Files: Makefile (per-file flag lists + stamps), cg_lists.mk (the lists), tools/cg_lg.sh, cg_redir.sh, cg_itcm.sh, runtime/gm_hot.h (HM_ITCM/HM_ARM/HM_DTCM attrs, unused so far).
- cg_lists.mk: CG_ARM = gm_draw gm_collide gm_wq plat_nds gm_builtins (compiled -marm -O2); CG_ITCM_LIBGCC = libgcc soft-float
  (addsub/i2f/l2f, muldiv, cmp, fix) + _divsi3/_udivsi3 copied to ITCM as __I_<sym>; ARM objects are objcopy-redirected to
  them (ARM BL reaches ITCM directly; Thumb callers would need a ~10 cycle veneer, so Thumb files/gen keep main-RAM libgcc).
  ITCM use 17.0 KB -> ~19.4 KB of 32 KB (raster_quad is 15.9 KB of it). Optional: CG_O3, CG_GENO2, CG_ITCM_<file>="fn ..." (per-function ITCM via section rename), CG=0 = old flags.
- Objects rebuild only when their flags change (per-object stamp), not on Makefile edits.
- Measured melonDS (deterministic; fps forced 30, scratchpad cg/run.sh, same testenv, 9600 frames), C avg ms before -> after:
  menu 21.1->16.7, House5 down 18.2->17.3, up 15.0->14.4, police HQ1 18.4->17.5, boss club 3 18.8->17.9, tutorial 11.5->10.5, metro 11.4->10.8
  (busy samples -5.5%). Logic L barely moves (gen code is Thumb -Os, calls main-RAM libgcc). All ARM files (+gm_core/value/assets/bg) = same gain, +11 KB code, so dropped.
- Not done / rejected: HW divider (runs on 33 MHz bus clock: ~72 ARM9 cycles in DSi mode, no faster than libgcc); sqrt (not in profile);
  LTO, DTCM data (needs stack depth measurement); clz-based __aeabi_i2f (int->float ~3% of samples, est. -1.5%, needs exhaustive bit-exact test);
  melonDS has no real I-cache model, so ARM code growth is unverified on hardware (kept small on purpose).
- Hot spots for other agents (flat %): soft-float ~16% (gm_draw_text_, gm_xform_pub, line_width, sprite_quad_fx, emit_quad), sub_render 5.5%, g_query_f 2.3%, strchr 1.9% (TESTENV only).
- Real tree full build not re-verified at the end: gm_draw.c currently fails to compile ('gm_rz' undeclared, another agent's in-progress edit); same Makefile built fine on the session-start snapshot.

## v1.5 LOGIC
Exact-behaviour logic cuts (PC HM_STATEHASH differential vs v1.5 reference: 520 SH lines, zero diffs over House5 D/U, PoliceHQ1, BossClub3, Office2):
- gmlc peephole: `scrIsSearching(sprite_index)` / `scrEnemyIsAttacking(sprite_index)` inlined as bit-mask predicates (gm.h gm_is_searching_i / gm_is_attacking_i, verified exhaustively vs the scripts).
- gm_collide.c: eager overlap-filtered collision-event gather (falls back to the full original-order gather on the first real hit), family rank table (no linear g_desc_index), lazy mask-texel shape completion (make_shape_lite + shape_complete) so place_free/place_meeting skip the sin/cos/scale setup unless the per-pixel test runs.
- gm_core.c: HM_GOTO/HM_CHEAT parsed once (HM_TESTENV only).
- Measured L per drawn frame (melonDS, new ROM vs base15; windows differ slightly): House5 down 4.8 -> 3.3 ms, House5 up 2.5 -> 2.0, office/other 7.2 -> 2.9, police HQ1 4.3 -> 4.2 (little gain), r3 7.0 -> 6.5. Per step = L*fps/60.
- Second pass (all hash-identical vs the same tree without these changes, 520 SH lines, HM_GRIDCHECK bad=0 apart from the 39 pre-existing fixed-point-vs-float shape diffs):
  - place_free / solid-only queries no longer scan every dynamic instance's `solid`: compact list g_dsol of dynamic solid instances, kept exact because every write of Instance.solid now goes through gm_set_solid() (gm.h; gmlc emits it; runtime writers in gm_collide.c / gm_perf_native.c converted; HM_GRIDCHECK validates the list on PC). Place_free scanned ~35 dynamic instances per call before.
  - scrMoveSolidOn/Off skip the walk when called twice in the same direction with no solid change (gm_solid_epoch) and the same instance set (gm_first_gen).
  - gmlc: events whose first statement is `exit` (e.g. objEmployeeDeadWall step, 78 events) compile to an empty function (no with-mark / fn-enter).
  - mp_grid_path (gm_path.c): memo of the last 8 A* cell sequences keyed on grid identity+content version, start cell, goal cell, diag.
- Measured with the SWEEP chunks (nitrofs_sweep, ch10+ rooms, tools/perf_sweep driver, L per drawn frame at 30 fps, vs SWEEP's L3 run): PoliceHQ1 6.3 -> 5.1, House4Upstairs 6.3 -> 6.4, BossClub3 6.0 -> 6.1, Mansion hall 6.2 -> 6.2, PoliceHQ3 6.2 -> 6.4 (late 17, carnage), ArcadeUpstairs 6.6 -> 7.7 (noise: scenario is random-seeded by timing). I.e. NO consistent gain in the carnage sweep: L stays ~6 ms per drawn frame (3 ms/step) there. In the l2 scenario (calm/alert, no carnage) PoliceHQ1 4.3 -> 3.0 ms (45.7 fps), House5 down 4.8 -> 3.3.
- Profile of the carnage rooms after the pass (melonp, stack-scan attribution is noisy): collision queries (g_query_f 5.5%, bbox_cached 4.5%, grid_free, gm_handle_collisions) ~15% of logic samples (g_query_f was 17% before), soft-float trig/adds ~10%, scrMoveSolidOff ~6%, gm_var_get/slot ~8%, B_mp_grid_path ~2-6%.
- NOT done (and why): off-camera skip of enemy steps (changes gameplay state, not exact; needs a design decision), static-world write barrier / removal of the per-step static validation, native C versions of scrEMeleeStep/scrPatrol (generated code is already plain C; no profile evidence of a win), remember_and_animate/update_positions reduction (<1% of samples in the profile), dedicated bullet step (objBullet step = one merge_color(random) call; bullet cost is in collision gather, ~5% of logic). Disk was full at one point; sweep artefacts deleted.

## v1.6 INSTANCE SLEEP (runtime/gm_perf_sleep.c; hooks: Inst.asleep (gm.h, was the unused has_col), gm_step -> gm_sleep_step() before the animation pass, `|| i->asleep` in gm_core.c begin/step/end lists, alarms, animation, animation-end, update_positions, outside events and gm_collide.c gm_handle_collisions (source side only))
- Sleepers keep existing (instance_number, with(), floor-clear counts, collision TARGETS, drawing). Sleeping only toggles Inst.asleep: nothing is created / destroyed / reset, so a dead enemy can never come back. Room store / restore creates fresh awake instances.
- Enemies (descendants of objEnemy minus the objEnemyIdle family, objInspector, objChief, objEGiveUp; no bosses, no Swat, nothing younger than 90 steps in the room): alert 0, valid (scrHearPlayer flag) 0, alertwait -1 and outside the camera rectangle +- R -> asleep (tested every 4th step). Wake: camera +- 0.9 R reaches them; hash of alert / alertwait / energie / valid / on / sprite_index changed by someone else (gunshot heard, alert propagation, damage, room trigger) kept in Inst.room_cell; no player, phone conversation, lower q.
- Weapons on the floor (objWeapon family) and settled floor particles (blood pools / splats, shards, debris, shells, gore pieces; governor age >= 12): asleep when standing still (speed 0, no alarm, no path); wake when x / y / speed / sprite change, weapons also when the player is within 64 px.
- Bullets (objBullet, objEBullet): destroyed outside camera +- 0.5 / 0.25 / 0.1 view size (q1/q2/q3, nothing at q0) and live count capped 40 / 24 / 14 (oldest outside the camera first).
- q: gm_sleep_set_level(int) (called by gm_perf_gov.c gov_set_q on every change, SWEEP's late-frame controller); R = 1.5 / 1.0 / 0.5 / 0.25 view widths / heights for q0..3; default q1. PC: HM_SLEEPQ=n fixes q, HM_NOSLEEP=1 disables, HM_SLEEPLOG=1 prints SLP lines every 120 steps. View is 480x270 so R=1 already covers most rooms.
- Validation (PC harness): LEVELS-A chain ch2-8 (lvla/auto_chain.txt) at q1 and q3: identical room sequence and frames (no enemy ever sleeps there, the chain kills them); ch8-13 chains (lvlb/chain2.sh, HM_SLEEPQ=3 vs HM_NOSLEEP=1): same room sequence, no soft-lock; ch9 (Swat) the score screens come earlier (rmScoreDetails f2896 vs f3176, room store 86880 vs 73203 bytes): random-number stream differs because sleepers do not call random(). Kill-all test (sweep driver, kill / tp away / tp back, re-entry): enemy count stays 0 in both modes. HM_STATEHASH is NOT identical to before any more (sleepers skip their random() calls); use HM_NOSLEEP=1 to get the old hashes.
- melonDS sweep (L per drawn frame, q1 default, same scenario as the v1.5 second pass; player is teleported among the enemies, so almost nothing sleeps): PoliceHQ1 5.1 -> 5.3, PoliceHQ2 6.3 -> 6.7, PoliceHQ3 6.4 -> 6.2, SwatDown 5.7 -> 5.3, SwatUp 5.7 -> 5.8, House4 Left/Mid/Right/Up 6.2/4.7/6.9/6.4 -> 6.1/4.7/7.1/6.2, Office Ent/2/3 3.2/4.2/4.5 -> 3.1/3.6/4.8, BossClub3 5.9 -> 5.6, Mansion hall 6.2 -> 6.3. I.e. noise-level at q1: the gain exists only when enemies idle far from the camera (PC calm phase: up to 8 of 12 enemies asleep at q3, 4 of 13 at q1 sometimes) and in the q2/q3 radii. Not measured at q3 on the console emulator (the sweep fixes q via HM_GOV_Q which also changes the cosmetic caps).

### v1.5 SWEEP, phase 3: adaptive quality governor (gm_perf_gov.c, gm_gov_frame / gm_gov_q)
- plat_frame_wait (plat_nds.c) calls gm_gov_frame(took_vblanks, est_lines, fps60) once per drawn frame. Overrun = took > 2 vblanks (the 30 fps budget; in dynamic-60 mode the 60->30 logic of plat_frame_wait is untouched, only frames missing even the 30 fps budget count). Up: >= 6 of the last 60 drawn frames (~2 s) overrun (steady) or >= 2 of the last 8 in the first 90 frames of a room (<1 s), hold-off 45 / 20 frames. Down: 300 consecutive frames without overrun and < 75 % of the line budget; to q0 after 900. q = 1 on every room entry. gm_sleep_set_level(q) is called on every change (weak stub in gm_perf_gov.c, LOGIC's gm_perf_sleep.c overrides it). PERFLOG line: `GQ f<step> r<room> q<n> up|down|room took<vbl> est<lines>`. Sweep builds: -DHM_GOV_Q=n pins the level (controller off); verified the adaptive path on melonDS: House3Basement/PoliceHQFloor3 rose to q2 within ~1 s, reset to q1 on room change, menu fell to q0 after ~30 s.
- Levels: q0 no caps/baking/culling changes (DS per-object overrides of DanceFloor/Score/Glimmer/PoolChair remain); q1 caps debris/casings 20, blood 16, pools 8, gore 12, particles 8, fx(smoke/sparks/impacts) 20, blood drops 12, score popups 3, effects live <= 90 steps, resting casings/debris/blood baked into the floor after 150 steps, corpses baked after 2 s, WallShadow baked; q2 half the caps, effects <= 40 steps, resting debris baked after 60 steps, corpses baked as soon as they stop, 1 popup, glimmer removed; q3 particles/smoke/drops 0, debris/blood 8, gore/pools 4, HUD sub-screen refresh every 4th frame (plat_nds.c hud_tick mask), draw-cull margin 0 (gm_core.c). Bullets (objBullet) are NOT capped (they hit enemies: LOGIC); casings and bullet effects are.
- Dead enemies never come back: only cosmetic objects and objDeadBody (never read by logic, only created) are baked/destroyed; enemies and the persistent-room instance store are untouched, a baked corpse lives in the floor composite (stashed with it).
- Fixed-q sweep, chapter 10+ rooms, melonDS, C avg/max ms (mean of 16 rooms: q0 18.7, q1 16.1, q2 15.3, q3 13.4): see the report.

## v1.6 CROWD MODE (gm_perf_sleep.c crowd_pass / gm_crowd_*; hooks: gm_path.c mp_grid_path, gm_collide.c N_scrLook, gm_native.c gm_native_draw_override)
- Active when more than N enemies are visible and active (camera rectangle), N = 6 / 4 / 3 at q1 / q2 / q3, off at q0 (build with -DHM_NOCROWD to disable; PC: HM_NOCROWD=1).
- Unalerted (alert / valid / alertwait) enemies that are not among the N nearest to the player run begin/step/end events every second step (Inst.asleep bit 1, parity serial+frame; movement, alarms, animation, collision events unaffected). Alerted ones and the N nearest every step.
- mp_grid_path: at most 2 new A* searches per step (cache hits free, HM_PATHBUDGET=n on PC); denied instances keep their previous route (first point moved to their position), queue FIFO (entries expire after 3 steps) and go first next step; an instance without a previous route is never denied.
- scrLook towards the player from > 160 px: every second step re-uses the previous step's result.
- q >= 2: far (> 200 px), unalerted enemies draw body only (no glow circle, no 2 black shadow copies), same variable side effects.
- PC check (Police HQ1, 18 extra police/patrol spawned, 33 enemies, iset alert -> chase): approach / alert counts / kills identical in shape with and without crowd mode, nothing reappears (enemy counts only fall). mp_grid_path is rarely called in these scenarios (3 calls in a 1500-step carnage run), budget 0 denies and nothing breaks.
- melonDS sweep with 18 extra enemies per room (scratchpad lg/sub2.txt; off = -DHM_NOCROWD): L per drawn frame off -> on: PoliceHQ1 8.2 -> 8.9, PoliceHQ2 9.6 -> 9.6, PoliceHQ3 9.7 -> 10.0, SwatDown 7.4 -> 7.4, SwatUp 7.5 -> 7.5, BossClub3 8.2 -> 8.5, Mansion hall 5.7 -> 5.9, House4Up 8.8 -> 9.0; late frames not better (PoliceHQ1 19 -> 23). NO measured gain: in the carnage scenario nearly everybody is alerted (runs every step) and the corpses leave quickly; the extra pass costs ~0.2-0.5 ms. Consider -DHM_NOCROWD until a scenario with many idle enemies in view shows a win.

## v1.8 RENDER (top-screen resolution evaluation, measured; melonDS, live-player scenario, 30 fps locked)
Measured where the top-screen time goes per drawn frame (PERFLOG Z/RZ/ring zones; boss club 3 / police HQ1 with live player):
draw-event loop 3.6-3.9 ms, 3D submit 1.2-1.5 ms, floor ring streaming 0.11 / 0.49 ms, compute_skips <0.2 ms, logic 3.0-3.6 ms, sub screen 2.9 / 6.6 ms.
- BG3 floor at half resolution (affine 2x): upper bound of the gain = the ring streaming = 0.1-0.5 ms/frame, and it would visibly pixelate the floor
  (the pak is already baked at render_scale 0.711 = 1 floor texel per screen pixel). NOT adopted. Only RAM would improve (composite 1/4).
- Lower-resolution dynamic sprite textures: CPU draw cost is per call (~19 us/sprite) not per texel, so only the texture upload / lz77 / card
  load on first use shrinks (the 38-41 ms max frames at room entry / new animation frames). Needs per-sprite tscale in the pak + a classification
  of decoration vs characters: NOT done, no measured average gain (<1 ms).
- Zoom-out (scale < 1.0): more instances on screen = more draw events: costs more, rejected. Static wall/floor decoration is already GPU layers
  (v1.3) and v1.7 removed wall shadows; merging more would save < 0.3 ms of the 3D submit.
- Adopted (lossless): ring_copy copies whole spans as 32-bit words (RING_SLOW restores the old loop): ring 0.49 -> 0.25 ms police HQ1,
  0.11 -> 0.05 ms boss club 3; C avg 20.2 -> 20.1 / 11.3 -> 11.3 ms (inside noise).
- Next real lever: police HQ with a live player is S 6.6 ms (HUD tile raster + minimap) and objEffector, not the floor / textures.

## v1.8 RENDER, part 2 (bottom screen, investigation; no behaviour change)
Police HQ1 with a live player: S 6.5 ms per drawn frame = HUD op pass 1.1 + tile raster 2.5 + convert 1.2 + cache find 0.2 (+ ~12 tiles / consumed HUD list).
New PERFLOG field " TH t:n" = per-tile re-render counts per 60 drawn frames. Dirty tiles in gameplay: col 3 bands 0-1 (score, 47/60), col 0 bands 9-11 (weapon / ammo, 23/60);
boss club: 12 tiles every consumed list. Dump of the score tile ops: two copies of every digit (shadow + body) whose x moves +-1 px AND whose colour cycles every list,
so neither the tile cache (0 hits) nor a colour-only throttle (tried: shape hash without colours, refresh every 2nd list) removes work: the shape changes each list. Throttle removed again.
Remaining levers (all change the look slightly, not enabled): consume the HUD list every 3rd drawn frame (10 Hz instead of 15 Hz: S about -33 %), freeze the score jitter / colour step.
objEffector: the score draw runs the full GML (string() concatenations, merge_color chains) every drawn frame; nothing lossless left beyond v1.5.
Pause / HM_AUTO esc: HM_AUTO is PC-harness only (lvla_autopilot), the DS testenv cannot press Start, so pause stays unverified on DS captures. Per-room sweep before/after not run: no change in this part to measure.

## v1.8 RENDER, part 3 (HUD list cadence, runtime/plat_nds.c hud_period)
The gameplay HUD list is now consumed every 3rd drawn frame at governor q2 (10 Hz at the locked 30 fps) and every 4th at q3 (q3 was already 4th everywhere); q<2 unchanged (2nd).
Only plain gameplay: gm_hud_mode, no pause (frozen), no objMaskMenu, no objPhoneConversation, player alive; dialogue, mask select, death screen, menus keep their old rate.
plat_hud_skip_next uses the same period (HUD draw calls are skipped on the frames in between). -DHUD_PERIOD_OLD restores the old cadence (A/B).
melonDS, scenario nitrofs_rd2 (2200 frames; police HQ1 with the player alive and objMaskMenu destroyed at +30, boss club 3 player still dies = death screen = unchanged rate):
  police HQ1: S 1.2 -> 0.7 ms, D 5.6 -> 5.5, C avg 10.6 -> 10.1 ms (max 18.9 -> 16.7)
  boss club 3: S 2.9 -> 2.9, C 10.4 -> 10.4 (player dead in that run: death screen keeps 15 Hz)
NOTE: the earlier "police HQ1 S 6.5 ms" of v1.8 part 2 was a test artefact: objMaskMenu was still alive in that scenario (sub_game off, mask-menu HUD path at full rate). Real gameplay S there is about 1 ms.
Not verified: appearance of the score / ammo update rate on a real DSi (10 Hz) and a pause / death transition capture.

## v1.7 BULLETS (profile + what was kept)
- Profile (melonDS, sustained 16-40 live bullets, Police HQ1 / Swat / Boss club 3; scratchpad lg/sub4.txt, driver commands `bullets:N:speed` and `volley:N[:dir]` in gm_perf_gov.c): E_objBullet events are absent from the top of the logic profile (< 0.7 %); 40 live bullets vs none: L 6.4 vs 6.3 ms per drawn frame, D identical. Bullet = one Inst (352 B aligned + 128 B variable table = ~0.5 KB); a wall / glass impact creates ~3.3 effect instances (objHit, objSmokeHit, 4 x objDebris per hit) ~1.4 KB, plus one-time effect textures (~135 KB texture cache). The RAM growth of a shootout is spawned enemies / gore sprites, not bullets (PC mallinfo: peak live 2011 K vs 2021 K with and without this work).
- Kept: per-step creation budget for impact / casing effects (gm_fx_deny in F_instance_create: debris+casings 10/6/4, hit+smoke 12/8/5 per step at q1/q2/q3; returns noone like a failed create; HM_NOFX=1 on PC disables), bullet live cap 32/20/12 (destroyed outside camera + margin, as v1.6), one start per sound per step and at most 4 one-shot sound starts per step (F_audio_play_sound), restored room instances never come back asleep (gm_rooms.c), PC creation log HM_CREATELOG=1.
- Tried and removed (no measurable gain): Inst / variable-table free lists, 8-slot variable tables, native objBullet step.
- NOT explained: Swat D 5.5 -> 6.5 ms in some sweep runs of the current tree vs the pre-bullet copy, also seen without bullets in the scenario; run-to-run differences of that size exist in the same tree (b0 6.5 vs c0 5.5), so it is probably scenario noise, but not proven.

## v1.9 ROOMS (ROOMS agent, 2026-10-30) — heavy decorative rooms + blood preservation
Files: runtime/gm_perf_rooms.c (new: aggregate dance floor, DS only), gm_draw.h (OP_ROOMFX = 6), plat_nds.c (present_op: 3 lines calling gm_rooms_present), gm_perf_gov.c (gm_gov_init -> gm_rooms_init, DiscoLights cadence, blood rules, sweep command `v17:N`). Scratchpad tools: rm/sw.sh (subset sweep: `SKIPBUILD=1 FRAMES=n DUMP=n SWEEPFILE=f PROF=1 ./sw.sh <name> '<room regex>'`; FRAMES must be about 2x the drawn frames of the sweep, the run does not stop at SWEEP DONE).
Measurement notes: melonDS, tools/perf_sweep scenario, 480 drawn frames per room (calm / alarm / carnage), 30 fps locked. The ENTER rooms (PoliceHQ1, Swat down, House3 down, House4 middle) kept objMaskMenu alive (Effector draw 15-21 units, S 4+ = test artefact, see v1.8): the sweep lines now get `@30:destroy:objMaskMenu`. Baseline = the tree as found (user v1.7 edits, SWEEP DanceFloor override) with the fixed scenario.
- DanceFloor (151 tiles basement / 25 downstairs; profile: df_draw 22 % + gm_draw_sprite_general_ 8 % + compute_skips 6 % of all samples): the first tile (master, lowest serial) follows the view centre (never culled), draws the WHOLE floor as one OP_ROOMFX op; gm_rooms_present writes 2 quads per visible tile straight to the GX registers (camera = modelview exactly like OP_STATIC, frame image from the master's animation, previous resident frame while a frame is still loading, pause tint supported, polygon / vertex budgets counted). Colours: the original formulas (h = y*0.1 + t, sdir = (x+y)*0.25 + t; aqua/fuchsia/white/gray merges, frame tint 0.5+0.5cos(12 sdir)) in integers, refreshed every 4th logic step like the original. Other tiles: invisible, image_speed 0, empty step/draw (a gm_rand() per tile per draw keeps the RNG stream moving). Fallback when the camera state is unusual or tiles are odd (angle/scale != identity): per-tile sprite draws with the same colours. The additive light sprite stays dropped (v1.5). -DHM_DF_OLD restores the v1.5 per-tile override, -DHM_NO_ROOMS disables the aggregate.
- DiscoLights: the view surface (software triangles + texture re-upload + subtractive draw) is redrawn every 2nd drawn frame; objDiscoLight.dir still advances (+4) on the skipped frames, strobe flag unchanged.
- Result (C avg ms [max], same scenario, before -> after): House3Basement 21.7 [47] -> 14.6 [34] (L 7.3->4.6, D 11.0->6.1, late 13->0); House3Downstairs 17.8 [33] -> 16.7 [31]; House3Upstairs 11.2 -> 11.5 (untouched); the rest below are NOT affected by the dance floor, differences are the blood change (see below) + noise: PoliceHQ1 13.9->14.7, PoliceHQ2 14.7->15.2, PoliceHQ3 19.9->19.8 [94->97], SwatDown 13.7->13.6, SwatUp 12.3->13.0, House4 Left/Middle/Right/Upstairs 13.7/12.2/14.1/15.3 -> 13.9/13.1/15.1/15.1, ArcadeUpstairs 15.2->14.7.
- NOT solved (honest): PoliceHQFloor3 C 19.8 and House3Downstairs 16.7 stay above the ~15 ms target. PoliceHQ3 per window: calm C 14.9, alarm 16, carnage with the player dead 23 (S 7-10 ms: the "YOU'RE DEAD! / R TO RESTART!" text of EffectorHouse / scrStoryDrawAmmo on the bottom screen, colour cycling every list; PoliceHQ1/2 (Effector) stay at S 2-2.5 in the same phase); House3Downstairs S 4.5 (same dead-player HUD) and L 5.2. Tried: HUD cadence 1 list per 3 drawn frames also for the death screen (hud_period without the "no player" exception): no change in S (6.8 / 4.5) -> reverted. Next lever: find why EffectorHouse's dead HUD re-rasterises many tiles (freeze its colour cycle while dead) - not started. Death spikes (C max 94-97 ms in PoliceHQ3) not investigated (SPIKES agent's area: texture upload of the dead-player sprite).
- Not touched: Swat / House4 / ArcadeUpstairs / PoliceHQ1/2 are 13-15 ms in this scenario (their cost is spread: enemy logic 4-6 ms, draw 5.5-7 ms, nothing dominates; per-object OS/OD of the sweep: DogPatrol / Enemy* / Police* steps, Effector draw, GlassPanel / WaterPuddle).
### BLOOD / corpses (gm_perf_gov.c, A/B switch: sweep command `@1:v17:1` = the v1.7 rules)
Problems found in the v1.7 governor: (1) a corpse (objDeadBody) was baked into the floor as soon as it stood still for 2 steps (q >= 2) = death animation frozen mid-play and the blood pool / squirts that the corpse spawns later (Headshot / Cracked / Scissor / ShotgunVomit / Throat sprites bleed for 60-220 steps) never appeared; (2) over the group caps, blood splats / pools / gore pieces were deleted unbaked when the 3-6 bakes per step were used up (or when a splat was still growing); (3) flying objBloodDrop retired by age (> 40 steps at q2) or off-screen never became the splat they become on landing (blood trail lost); objBodyPart (severed limbs) were deleted by the same rule, without the pool.
Now: corpse baked when the original says it is final (`done` = addToSurface) or after 300 steps (200 at q3) standing still with bled = 1; blood / pool / gore over the cap wait for a free bake slot (never deleted); a retired blood drop creates the objBloodSplat it would have created (same scales, <= 6 creations per step), a retired body part is baked (+ the 0.5-scale pool if it had not bled yet). Everything baked goes to the floor composite (gm_bg_px) exactly as before; it persists for the whole room visit and, for persistent rooms, across floor changes through the gm_bg.c stash (2 rooms, dropped only when RAM runs out). Caps still apply only to flying drops / smoke / sparks / bullet effects / shards / casings.
Verification (melonDS frame dumps, PoliceHQ1 and Swat down, same carnage scenario, both rule sets in one ROM): blood pools, splats and the dead player's pool stay visible in the floor in both; new rules show the corpse instance / pool growing for longer (scratchpad rm/bl/swat_cmp.png, phq1_cmp.png). The scenario is not frame-identical between runs (timing), so the comparison is visual + CEG counters (baked / removed), not a pixel diff. Cost: DeadBody instances live longer (+0.4 ms in carnage windows; the blood-heavy rooms read +0.5..1.0 ms C avg in the table above).
### Unverified
- GX register path of OP_ROOMFX only on melonDS (z order base z=0 / frame z=1 over the pz allocator, poly ids for A3/A5 frame textures, 6100 vertex budget); real DSi depth / clipping behaviour untested. Dance floor looks right in the dumps (tile grid + colour cycle + camera tilt, scratchpad rm/df2/df_top2.png / df_top3.png); no pixel comparison with the PC game.
- DiscoLights at half rate: beam motion is 15 Hz steps at the right speed; look not compared on hardware.
- Blood stash dropped on low RAM (gm_bg_build retry) still loses the other floor's decals; not triggered in the tests.

## v2.0 MERGE (MERGE agent, 2026-11-06) — user tree 2026-11-05 folded into the v1.5-v1.9 tree
- Ported FROM THE USER TREE (all marked `/* from user tree 2026-11-05 */`): plat_nds.c = SD perf.log buffer in hm_ramlog (off under HM_TESTENV), PALMEM_LOG 17 + VRAM F/G as texture palette slots 4/5 (96 KB usable, 96..128 KB reserved at buddy_init), v1.8 flat magenta bottom-screen backdrop (replaces the v0.7 sun/scanlines one), VHS minimap post-pass (vhs_gl/vhs_char/vhs_post + call), HM_ALLOW_60 (HM_DYN60 kept as alias), gm_story_scene_now/gm_scripted_death_room + the three death-guard hunks (objPlayerBombDead, absent>=60, scripted-death rooms, both_wait), PRESENT_TAIL/present_soft_full; gm_core.c = v1.8 anti-loop guard on gm_force_restart_req (1800 frames); main.c = HM_MAX_STEPS (2) catch-up cap; gm_native.c = rmDream3 veil 176; Makefile = TARGET=perf, TARGET=emu (+EMU16), EXTRA60=1, portable flag-stamp rule.
- KEPT MINE (user side was my older v1.4/v1.7 code or the same idea implemented twice): gm_perf_gov.c in full (adaptive q governor + v1.9 blood/corpse rules beat the single k_cap + gm_gov_late shift), gm_core.c off-screen debris sleep (superseded by gm_perf_sleep.c Inst.asleep), plat_nds.c hud_period cadence (v1.8 part 3, beats the gm_gov_late hud_mask), -DHM_NOCROWD, and every other file untouched (gm_collide/gm_path/gm_wq/gm_raster/gm_builtins/gm_perf_native/gm_perf_mem/gm.h/gm_draw.h/gm_rooms/gm_preload/gm_assets/gm_bg/gmlc.py are all newer in my tree).
- NOT MERGED, needs the user's decision: `gm_gov_late` (their main.c raised it on late frames and their governor halved the caps per level) — my adaptive governor already raises q on overruns, so porting both would double-tighten the cosmetic caps and invalidate the v1.9 ROOMS measurements. Build: `make BUILDDIR=build/nds ELF=build/HotlineMiamiDS.elf ROM=build/HotlineMiamiDS_v20.nds` OK; melonDS smoke test not re-run after the last two ports (scope cut).

## v2.1 SPIKES (SPIKES agent, 2026-11-06) — worst frames, not averages
Target (feedback/README_v20.md): no drawn frame above ~33 ms in melonDS once a room has faded in, averages not worse.
Files touched: `runtime/plat_nds.c` (budgets + probes), `runtime/gm_perf_spikes.c` (mask preload + richer SPK line),
`runtime/gm_spk.h`, `runtime/gm_preload.c` (one line), `runtime/gm_assets.c` (one hunk). **`gm_perf_gov.c` NOT touched**:
the v1.9 ROOMS blood / corpse rules and GOV_QMIN are exactly as they were, no dead enemy can respawn, and no hunk marked
`/* from user tree 2026-11-05 */` was changed (16 of them still in plat_nds.c, 1 each in gm_core.c / main.c / gm_native.c).
A/B switch for the whole section: `-DHM_NO_SPIKES21`; the mask preload alone: `-DHM_NO_MASKPRELOAD`.

### Instrumentation fixed first (both were lying)
- `gm_spk[]` was declared `[32]` while the enum already ran to 35, so `SPK_EV_ONE / SPK_EV_MO / SPK_ROOMCALLS / SPK_EV_T`
  wrote past the array (that is the "one39821952 mo40392425" garbage in the v1.9 logs). Now `[48]`.
- The SPK line gained `sr(mov dt flip mof mm)` and `mo(cls fade img place fl)` = the parts of `sub_render()` that the
  `pf_sub[]` stages never covered. Those two fields found the two biggest offenders below; without them the whole cost
  just showed up as an unexplained "S".
- Harness: scratchpad `sp/sw.sh` (run_sp.sh + the v1.9 `@30:destroy:objMaskMenu` on the ENTER rooms + a capped run.log;
  one early run wrote a 4.5 GB log and filled the disk), `spk.py` for the worst drawn frame after the entry fade.

### What the spikes were
1. **`mo_build_image()` (mask column / dialogue portrait OBJ image) = 15.6 ms of software raster** in one frame: the
   recurring S 20-26 ms frames of PoliceHQFloor1 / House4Middle / House3Downstairs / SwatDownstairs.
2. **The "first atomic build" of a dialogue screen: 42-48 HUD tiles unsliced in ONE frame = 48 ms** (v1.1 deliberately
   skipped the tile budget there) — the 88-90 ms worst frame of PoliceHQFloor3, and MansionMainHall's.
3. **Texture eviction storms**: a reservation that found no free aligned block called `evict_one()` until the buddy
   coalesced — 218 `evict_one` + 15 `make_room` for 2 textures in one frame of House4Upstairs (60 ms inside
   `tex_for_frame`, C 75 ms), 138 in HospitalTopFloor (C 45 ms).
4. **A collision mask read from the card in the LOGIC phase**: `spr_mask()` loads a sprite's whole 1 bpp mask on first
   use; ArcadeUpstairs f8842 = 89 KB in 3 reads = 19.8 ms inside one objWeaponThrow collision event (C 43.1 ms).
5. The HUD tile budget was measured with the raw `REG_VCOUNT`, which **wraps every 263 lines**, so a rebuild longer than
   one frame folded back under the budget.
NOT the cause, against the brief's suspicion: the **instance-creation burst on death / kill**. `SPK_CR_T` is 0.5-1.2 ms
for the worst bursts (30-112 creations in one step). Spreading it would change gameplay timing for no measurable gain,
so it was not done. What the burst costs is the first-use asset loading it triggers (4.), hence preloading, not throttling.
The dead-player texture upload (the brief's prime suspect for PoliceHQFloor3) is NOT in the worst frames at all:
`tex_crit` + the v1.6 priority path already handle it; PoliceHQFloor3's 90 ms frame was 2. above.

### Changes
- `plat_nds.c` `frame_over_deadline()` / `frame_lines_used()`: a drawn frame at the locked 30 fps is 2 vblanks = 526
  scanlines, counted with the monotonic `plat_lines()` from the mark before the drawn logic step (`wl_step0`, moved up).
  Past `FRAME_DL_LINES` (460) the deferrable work of the frame stops.
- HUD tile loop: budget measured with `plat_lines()`, plus the absolute frame deadline, and the atomic (dialogue) first
  build is sliced too. `dl_shadow` is still flipped to VRAM only when every tile is done, so the dialogue screen still
  appears complete, one or two frames later.
- `mo_frame()`: the OBJ image rebuild is deferred (max 4 frames in a row) when `frame_lines_used() + <what the last
  rebuild really cost, measured> > FRAME_DL_LINES`. The OBJs are hidden while the image is not ready anyway.
- `tex_reserve()`: `EVICT_BUDGET` (24) evictions per drawn frame, counted in `evict_one()` + `make_room()`. Over the
  budget the reservation fails like a spent upload budget: the quad keeps its previous resident frame and the request is
  retried next frame (`note_starved` gives it priority). `tex_crit` (dead player's body) exempt, so it can never vanish.
- `miss_budget_spent()`: a first-use card read / LZ77 decode is also refused once the frame is past the deadline (the
  v1.6 `MISS_BUDGET_LINES` 40 still applies first). `tex_crit` exempt.
- **Collision masks preloaded during the room-entry fade** (`gm_spikes_preload_masks()` in gm_perf_spikes.c, called from
  `gm_spikes_preload_room()`, plus one `gm_spikes_mask_one()` call in gm_preload.c's death/gore/weapon loop): every
  sprite/mask an instance in the room uses, the lists both preloaders already walk, and a learned list fed by
  `gm_spikes_learn_mask()` from `spr_mask()` whenever a mask still had to be read mid-room. Bounded by `MASK_CAP`
  (768 KB per entry). The memory is the same as before (spr_mask caches it for the session either way), only the moment
  changes, so this is a pure prefetch: no gameplay effect.

### Result (melonDS, tools/perf_sweep scenario, 480 drawn frames per room, 30 fps locked; C max = worst drawn frame
after the room-entry fade, C avg = per-room average, ms)
| room | C max before | C max after | C avg before | C avg after |
|---|---|---|---|---|
| PoliceHQFloor3 | 90.4 | 41.6 | 20.8 | 20.9 |
| House4Upstairs | 75.1 | 35.0 | 16.0 | 15.9 |
| HospitalTopFloor | 45.0 | 25.5 | 11.8 | 12.9 |
| ArcadeUpstairs | 43.1 | 34.9 | 15.7 | 15.2 |
| SwatUpstairs | 39.4 | 34.0 | 12.5 | 12.6 |
| SwatDownstairs | 39.0 | 29.6 | 13.7 | 13.4 |
| PoliceHQFloor1 | 37.9 | 35.0 | 15.0 | 14.5 |
| House4Middle | 35.9 | 32.5 | 12.7 | 12.6 |
| House3Basement | 34.8 | 39.8 | 14.7 | 14.6 |
| House3Downstairs | 32.8 | 31.3 | 16.5 | 16.7 |
| MansionMainHall | 29.1 | 26.8 | 10.8 | 10.7 |
| House4Right | 26.6 | 26.7 | 14.6 | 14.7 |
| PoliceHQFloor2 | 26.3 | 25.0 | 14.9 | 15.1 |
| House3Upstairs | 26.3 | 21.6 | 11.8 | 11.7 |
| House4Left | 25.7 | 27.8 | 13.3 | 13.8 |
| BossClubFloor3 | 23.4 | 23.2 | 13.6 | 13.7 |
| OfficeFloor3 | 23.0 | 28.9 | 11.7 | 11.8 |
| NoodleShop | 22.3 | 23.7 | 11.9 | 12.2 |
| Bar3 | 10.7 | 10.8 | 4.7 | 4.6 |
| Hideout | 10.2 | 9.3 | 3.4 | 3.4 |
Averages unchanged (+-0.5 ms, HospitalTopFloor +1.1 because its scenario reached further into the fight). Blood is
untouched: the censuses of the "after" run show MORE floor blood alive than before (ArcadeUpstairs cos 23 -> 34,
body 2 -> 4; House4Upstairs BloodSplat / BloodPool / BloodSquirt in the top draw types).

### Still above 33 ms (honest)
- **PoliceHQFloor3 41.6, 51 frames >= 28 ms.** What is left is the **dialogue hardware path**, not the death screen:
  `dt_frame()` (the v1.3 dialogue tile layers) costs 19.9-27.4 ms on the frame where a new line appears, plus
  `mo_build_image` 7.4 ms for the portrait animation and the 2.7 ms `dl_shadow` -> VRAM flip. The sweep fights a carnage
  scenario *during* the Chief's phone conversation, which real play does not; but a 27 ms `dt_frame` is a genuine spike
  whenever a dialogue line changes. Slicing it would show half-drawn text, so it was left alone.
- **House3Basement 39.8, SwatUpstairs 34.0, ArcadeUpstairs 34.9, House4Upstairs 35.0, PoliceHQFloor1 35.0**: carnage
  frames that are logic + draw bound (z7 collisions 7-10 ms, z4 step 5-7 ms, z12 draw 5-9 ms, 30-112 creations in the
  step). No budget can fix these without changing gameplay; the adaptive governor already raises q after them.
- **OfficeFloor3 28.9 / NoodleShop 23.7 / House4Left 27.8** have **no** post-fade SPK frame >= 24 ms in either run: those
  figures are the PF-window max, i.e. room-entry frames, not gameplay. Same for the "regressions" there.
- The recurring S 20-26 ms frames that remain in the ENTER rooms (PoliceHQFloor1, House4Middle, House3Downstairs,
  SwatDownstairs) are the **mask-selection screen in the first ~30 frames of the room window** (the v1.8 test artefact:
  the sweep's `@30:destroy:objMaskMenu` is too late, `spk.py --fade 8` still counts them). With `--fade 40` those rooms'
  worst gameplay frames are 24.1-28.4 ms.

### Unverified
- Real DSi: nothing measured on hardware. melonDS is optimistic (no cache model).
- `FRAME_DL_LINES` = 460 was chosen from the measurement, not swept; a run with 400 was started and abandoned (the
  sandbox clock made it too slow), so a tighter deadline may still buy a few ms on the logic-bound carnage frames.
- `EVICT_BUDGET` = 24 and `MASK_CAP` = 768 KB were not swept either. If a room ever needs more than 768 KB of masks the
  rest still load lazily (the learned list picks them up on the next entry).
- PC `HM_STATEHASH` differential NOT re-run (only `-fsyntax-only` on the three shared files). No logic file was changed;
  `gm_assets.c` gained a prefetch hook only.
- melonDS smoke test: the sweep ROM boots, the title menu renders correctly (magenta bottom gradient of the v2.0 merge
  present) and every one of the 20 rooms ran at 30.5 fps in the same run. The **default `make` ROM** builds and boots
  ("Game is now booting") but renders black in the headless libretro frontend — the pre-change `build/HotlineMiamiDS_v20.nds`
  does exactly the same there, so it is a harness/BIOS-config issue, not a regression; not investigated further.

## v2.2 DEADHUD (DEADHUD agent, 2026-11-06) — the dead-player bottom-screen HUD
New file `runtime/gm_perf_deadhud.c`; `plat_nds.c` touched in 2 places only (one call after the HUD list is copied in
plat_present, one PERFLOG field `dh<dead lists>/<normalised>/<captures>` in the " H " line). Nothing else: no
`gm_perf_gov.c` change (v1.9 blood/corpse rules + GOV_QMIN intact), no v2.1 budget touched, no hunk marked
`/* from user tree 2026-11-05 */` changed, no logic/gameplay file touched (timing is bit-for-bit the same; the GML
still runs its own phase, only the ops handed to the bottom-screen rasteriser are snapped). A/B: `-DHM_NO_DEADHUD`
(counters stay, replay off).

### Why it cost what it cost
`scrScoreDraw` / `scrScoreDrawStory` (self[3] = "YOU'RE DEAD!") and `scrStoryDrawAmmo` (self[10] = "R TO RESTART!")
place the shadow and the body copy of every glyph at `x + lengthdir_x(1, a)`, `y + lengthdir_y(1, a)`, rotated by
`lengthdir_x(2, a*1.34)`, with `a = self[4]` advancing 18 deg per consumed HUD list (+10 in scrScoreDraw, +8 in
scrStoryDrawAmmo) and a merge_color chain of the same phase. 18 deg is 20-periodic but `a*1.34` is not (period 1000
lists) and the colours drift, so every list produced a new op byte pattern: the v0.8 rendered-tile cache (which IS
enabled on the death screen - `sub_game` is cleared there, no minimap over the text) scored 0 hits and ~12 tiles were
re-rasterised per list for as long as the player stayed dead. That is why v1.9's HUD-cadence attempt bought nothing:
the work is per dirty tile and each new list dirties them again.

### What was done (option (a) of the brief, generalised)
While dead (objPlayer gone + objPlayerDead/objPlayerBombDead present, no mask menu / dialogue), the first DH_N = 6
consumed lists after the text settles are let through unchanged and their glyph quads (4 vertex positions, 4 colours,
alpha) are captured; every later list has its glyph quads overwritten with one of those 6 states, ping-ponged
(0,1,..,5,4,..,1) and held DH_HOLD = 2 lists each -> an exactly 20-list (~1.3 s) period. The wobble and the colour
pulse are the original's own values, just periodic instead of drifting, so the tiles repeat and come out of the cache
(1 KB memcpy). The capture is keyed on (glyph id sequence, glyph centres +-2.5 px) and rebuilt whenever the text
really changes (the "R TO RESTART!" box slide-in, a different string, a different glyph count), so nothing is ever
stale. Ops with alpha < 0.99 (the fading "[START] TO RESTART" hint) are left alone. Ring = 6 x 160 ops x 52 B = 50 KB,
malloc'd on the first death screen and freed on revive. Gives up (draws as before) above 160 glyph ops.

### Measured (melonDS, tools/perf_sweep, 480 drawn frames/room, 30 fps locked; scratchpad dh/sweep2.txt = the v2.1
scenario + `@150:destroy:objPhoneConversation` in PoliceHQFloor3 so the death screen is not hidden behind the Chief's
dialogue, + `@N:log`. Figures = the three fully-dead 60-frame windows w5/w6/w7 of each room, before = -DHM_NO_DEADHUD)
| room (dead window) | S before | S after | S max before | S max after | C avg before | C avg after | HUD tiles/60f before | after |
|---|---|---|---|---|---|---|---|---|
| PoliceHQFloor3 | 2.67 | 0.70 | 6.3 | 1.8 | 17.8 | 16.3 | 308 | 0 |
| PoliceHQFloor1 | 2.93 | 0.67 | 6.3 | 1.8 | 17.3 | 14.8 | 340 | 0 |
| BossClubFloor3 | 3.03 | 0.60 | 6.3 | 1.8 | 16.6 | 14.6 | 352 | 0 |
| House3Downstairs | 4.73 | 3.50 | 9.2 | 9.2 | 18.6 | 17.4 | 172 | 120 |
Per-room C max after the entry fade (spk.py) is unchanged: House3Downstairs 31.3 -> 31.3, PoliceHQFloor1 34.8 -> 33.7,
PoliceHQFloor3 40.8 -> 41.4, BossClubFloor3 22.9 -> 26.5 (those worst frames are entry / carnage frames, not the death
screen; the small ups and downs are the governor sitting one q lower now that the sub screen is cheaper).
House3Downstairs keeps 6 dirty tiles per list - but its ALIVE windows have the same 6 (S 3.56 alive vs 3.50 dead after,
vs 3.50 alive / 4.73 dead before), i.e. the death-screen surcharge there is gone and what is left is that room's
ordinary HUD churn, not the dead text.

### The brief's other options, and why they were not taken
- (b) cache the rasterised block and recolour through palette entries: the tile cache already stores the rasterised
  block; the only thing missing was repeatability, which (a) restores at zero extra VRAM. A palette path would need
  ~8 reserved sub BG entries (2 colour layers x 4 glyph levels) and would still need the geometry to stop drifting.
- (c) the dt_* hardware tile path: v2.1 measured `dt_frame()` at 19.9-27.4 ms on a line change, and the death text
  changes every list, so it would pay that over and over. Clearly worse; not implemented.
- (d) nothing cheaper in the profile: after (a), S in the dead window is 0.6-0.7 ms, i.e. the op pass alone.

### scrStoryDrawAmmo in normal gameplay (checked, not changed)
Its ammo colour cycles the same way (`merge_color(0, 128, 0.25 + lengthdir_x(0.25, self[4]*4))`) but its x is fixed;
the score / combo text above it wobbles exactly like the dead text. It does not matter, because the tile cache is
switched OFF during gameplay on purpose (`cacheable = !sub_game`, v1.5: 0 hits measured, the live minimap overlaps
those tiles anyway), so there is no cache to miss: what pays there is the v1.8 part 3 cadence (10 Hz at q2, 7.5 Hz at
q3). Measured alive S in this run: BossClubFloor3 0.7-0.9, PoliceHQFloor1 1.4-2.0, House3Downstairs 2.6-3.5 ms.
Extending the periodic trick to the live HUD would not help (score / combo strings change constantly, so the capture
would be rebuilt every list) and would risk the look of the live HUD, so it was left alone.

### Verification / unverified
- melonDS frame dumps of the dead window (rmHouse3Downstairs, rmPoliceHQFloor3): "YOU'RE DEAD!" complete and legible
  on its black box top-centre-right, "R TO RESTART!" complete bottom-left, both in their original places, no minimap
  over them, and the colour pulse still runs (white -> cyan -> magenta across consecutive dumps). Top screen in the
  same frames: blood pools, splats, gore and the corpses (including the dead player's pool) all present.
- Default `make` builds; the run.sh ROM boots, the title menu runs at 30.5 fps and a level (r42, with objPlayerDead
  alive in it) at 30.5 fps.
- NOT verified: real DSi (melonDS only, no cache model); the look of the 20-list pulse period on hardware; a
  pixel-exact before/after diff of the death screen (the runs are not frame-identical in the dumps, the comparison is
  visual + the fact that the replayed states are the GML's own op bytes); DH_N / DH_HOLD were not swept.

## v2.3 OOM (OOM agent, 2026-11-06) — the real-DSi "Data abort addr 00064000" crash
A photo of a real DSi running `build/HotlineMiamiDS_v22.nds`: `ARM9 Guru Meditation Error / Data abort. pc 0222CA94
addr 00064000`, `r0 00064000 r2 00000044 lr 0222CA84 sp 02FF7354`, with `0201BF20` (= `gm_emit_op_`, gm_draw.c) on the
stack. New file `runtime/gm_mem.h` + the second half of `runtime/gm_perf_mem.c`; 15 runtime files touched.
A/B: `-DHM_OOM_UNSAFE` restores the old display-list grow (reproduction only). No `gm_perf_gov.c` change (v1.9 ROOMS
blood / corpse rules and GOV_QMIN intact), no hunk marked `/* from user tree 2026-11-05 */` touched, no gameplay
timing changed. Blood, gore and corpses are untouched.

### Root cause — confirmed exactly, not guessed
`sizeof(PVert)` is 16, so `sizeof(DrawOp)` is **100** bytes (4 + 6 + 2 pad + 64 + 16 + 4 + 4). The faulting
instruction, disassembled from the very ELF that crashing ROM was built from, is
```
0222ca80 <__aeabi_memcpy4>:  cmp r2,#32 / blt / push / subs r2,r2,#32 / ldmge r1!,{r3-sl}
0222ca94:                    stmiage r0!, {r3, r4, r5, r6, r7, r8, r9, sl}   <-- pc, the faulting STORE
```
so `r2 = 0x44 = 68 = 100 - 32` is the memcpy's own remaining count after its first `subs`, i.e. **the copy was
exactly `sizeof(DrawOp)` bytes**, and `r0 = 0x64000 = 409600 = 4096 * 100`. That is `ops == NULL` with `n == 4096`:
```c
if (gm_dl.n >= gm_dl.cap) { gm_dl.cap *= 2; gm_dl.ops = realloc(gm_dl.ops, gm_dl.cap * sizeof(DrawOp)); }
gm_dl.ops[gm_dl.n++] = *op;                 /* <-- NULL + 4096*100 */
```
A display list standing at cap 4096 asked `realloc` for **819 200 bytes in one block**, got NULL, assigned that NULL
straight back over the pointer it still needed, and the next op was memcpy'd to 0x64000. The loaded registers even
name the op: `r3 = 1` = `OP_QUAD_TEX`, `r4 = 0x00070103` = `TexRef{kind=3 (TEX_FONT), id=7}`, `r6/r7 = 36.5f/90.0f`
screen x/y, `r8/r9 = 101.5f/48.0f` texel u/v — **a text glyph quad**. The brief's diagnosis was right; this pins down
the exact list, element size, element count and the op that died.

### Why melonDS never reproduced it (the second bug, and the more useful finding)
`main.c`'s `HM_EMU16` set `fake_heap_end = 0x02F00000`. The DSi crt0 installs `__eheap_end` = `ORIGIN(ewram) +
LENGTH(ewram)` = **`0x02E80000`** (`dsi_arm9.mem`: `15M - 512k`). **Every melonDS measurement since v0.x therefore ran
with 512 KB of heap the hardware does not have.** `HM_EMU16` now takes `__eheap_end` from the linker, so the harness
models the real heap. Re-measuring the v2.2 code with the corrected heap, at the worst point of the l2 scenario:
```
MEM free1492K cntg860K used9476K peak9518K      (hardware-accurate heap: fake_heap_start 0x023c8fc0 .. 0x02e80000 = 10.7 MiB)
```
**860 KB contiguous against an 819 200-byte request.** That is the whole crash: on the harness it just fitted, on the
user's hardware (heavier rooms, longer session, more learned masks) it did not. It also explains the reported fps:
once the heap is that tight the texture cache evicts and re-reads constantly, which is the v2.1 "eviction storm"
again, this time caused by RAM rather than by VRAM.

### 1. Hardening — an allocation failure can no longer be a wild write
`gm_mem.h` / `gm_perf_mem.c` provide `gm_grow_` (`GM_GROW` / `GM_GROWM`), `gm_grow2_` (`GM_GROW2`, two parallel
arrays, both grow or neither does) and `gm_realloc_` (`GM_REALLOC`). All of them **assign to a temporary first**, so a
failure leaves the old pointer and the old capacity exactly as they were — the buffer is still valid and still as long
as `cap` claims — and return 0 so the caller must drop the work. Every failure calls `gm_oom_note()`, which counts it
and arms the emergency release. On failure they retry with progressively smaller targets down to exactly what was
asked for, so a buffer that cannot grow by half can usually still grow by a little.
Growth is `x2` while the buffer is under 256 KB (keeps the per-frame hot paths amortised O(n)) and `x1.5` above it, so
the contiguous block a long display list asks for is ~25 % smaller than the doubling that failed.
All 117 `malloc` / `calloc` / `realloc` sites in `runtime/*.c` were audited. What each one does now when it fails:
- **`gm_draw.c` `gm_dl_reserve()`** (the crash site, now the single entry point for all display-list growth, used by
  `dl_push`, `gm_emit_op_`, `gm_wq.c` and `gm_perf_rooms.c`): the op is **dropped**. One missing glyph, not a Guru
  Meditation. `DL_HARD_CAP` 12288 is a runaway guard only (the worst measured frame is ~4.3k ops).
- **Surfaces** (`gm_emit_op_`): `gm_surface_flatten()` is run to make room; if that still is not enough, drop the op.
- **`gm_collide.c`** (14 sites, the logic phase, where results must stay exact): a cell-start table that cannot grow
  **coarsens the grid** instead (down to 1x1 — `g_cellrange()` clamps every bbox, so a coarser grid returns *more*
  candidates, never fewer); a static table that cannot grow sends the instance down the **dynamic** path (every query
  scans that list in full, so the candidate set is still a superset); cell arrays that cannot hold `tot` entries
  **rebuild the whole grid all-dynamic** rather than leave `g_cstart`'s prefix sums disagreeing with `g_cell` (which
  would make queries read past it); `g_dsx` is now bounded by its own `g_dsx_cap` everywhere instead of being assumed
  to be `g_dyn_cap` long. `gm_grid_lowmem_reset()` (called from `gm_mem_room_switch`) allows statics again next room.
- **`gm_core.c`**: a failed id-table rehash **keeps the old table** (the old code dropped every live id and then
  faulted) and refuses the insert rather than probing a full table forever; same for `var_grow` + `gm_var_slot`, which
  now hands back a scratch slot instead of spinning or dereferencing NULL; the four lockstep depth-sort arrays grow
  through one `dgrow()` so `dcap` only rises when all four really grew.
- **`gm_value.c`**: strings become empty, array cells become a scratch cell, `temp_push` leaves the object out of the
  temp list (so it stays normally refcounted) instead of writing past it.
- **`gm_wq.c`**: `g_need()` now reports failure and `g_bad` latches it, so a truncated GX command list is **thrown
  away** (it would be invalid GX input) and the layer is drawn the ordinary dynamic way.
- **`gm_rooms.c`**: `buf_put` marks the room store unusable (`cap = -1`) on failure and the store is **discarded**, so
  the room is re-created from the pak instead of deserialised from a torn buffer.
- **`plat_nds.c`**: the HUD snapshot keeps the previous frame; `compute_skips` keeps its buffers (the old code
  assigned `realloc`'s NULL back and leaked the block it still needed) and just skips the skip analysis.
- **Boot-time tables** that the whole tree indexes without a NULL test (`pak_load` of the sprite / room / font
  directories, `gm_obj_desc`, the value heap, the VRAM buddy bitmaps) call `gm_fatal` — there is nothing to degrade
  to, and a clean message beats a data abort.

### 2. Budget — the caches size themselves from the measured free heap
`gm_free_ram()` = `fake_heap_end - sbrk(0)` + `mallinfo().fordblks`; `gm_free_contig()` = the sbrk headroom alone,
which is the honest limit for one big block and the number that actually ran out. `gm_mem_tick()` (called once per
frame from `plat_frame_mark`, the only point where no `TexSrc` is in flight) refreshes both, tracks the peak and runs
any armed emergency. `GM_RAM_MARGIN` = 768 KB must stay free at all times.
`gm_mem_budget_init()` runs at every room switch, between `leave_room` and `enter_room`, and sets
`tcache = (free + tcache_used) - GM_RAM_MARGIN - GM_ROOM_RESERVE(1.25 MB)`, clamped to [384 KB, 3.5 MB]. The old fixed
constants are now fractions of that one figure, keeping the v2.1 ordering at any budget: `TCACHE_BUDGET` (gm_raster.c)
is the budget itself, `SP_CAP` 6/8, `PL_ROOM_CAP` 11/16, masks 3/16 capped at the v2.1 768 KB. Every preload loop also
stops on `gm_mem_low()`, so a prefetch can never be the thing that causes the failure it exists to hide.
This also fixes a v2.1 inconsistency: `gm_perf_spikes.c` preloaded up to 768 KB of collision masks per room entry
while `gm_perf_mem.c` dropped everything above a fixed 384 KB at the next switch. Both now use `gm_budget_masks()`.
Emergency path (`gm_mem_emergency`, armed by any failure, also reachable as `gm_mem_trim` from gm_bg.c's v1.7 retry):
drop all collision masks, shrink the texture cache to its 384 KB floor, drop the background stashes. All three are
pure caches, re-read on use.
New PERFLOG field in the `" H "` line:
`MEM free<K> cntg<K> used<K> peak<K> tc<used>/<budget>K msk<K> dlc<gm_dl/under/hud caps> oom<failures>`.

### 3. Verification (melonDS, hardware-accurate heap, l2 scenario)
Test-only flags, all off in shipping builds: `-DHM_HEAPCAP=N` (cap the whole heap at N bytes),
`-DHM_OOM_INJECT=N` (fail every Nth allocation once a room is up), `-DHM_DLCAP0=N` (shrink the display lists' initial
capacity so the grow path is walked often), `-DHM_OOM_UNSAFE` (restore the v2.2 grow).
| build | aborts | PERFLOG 60-frame blocks | allocation failures |
|---|---|---|---|
| `HM_OOM_UNSAFE` + `HM_OOM_INJECT=50` + `HM_DLCAP0=32` | **284046 `bad CPU mode 2000001F`** (ARM9 abort), froze entering the gameplay room | 3 of 5 | 1 |
| hardened, same injection | **0** | 5 of 5 | 3, survived |
| hardened, `HM_HEAPCAP=8388608` (8 MB vs the DSi's 10.7) | 0 | 26 | 0 — the budget clamped the caches to the floor first |
| hardened, `HM_HEAPCAP=6815744` (6.5 MB) | 0 | 27 | 0 |
| hardened, `HM_HEAPCAP=5242880` (5 MB, heap genuinely exhausted: free 88K, **contiguous 3K**) | **0** | 18 | **55, all survived**, all four rooms still reached |
So the crash reproduces on demand and does not happen in the hardened tree, including with less than half the
hardware's heap and a genuinely empty allocator. Visuals degrade (at 5 MB the bottom-screen HUD list stays empty);
nothing aborts.

### Measured heap, per room (hardware-accurate heap = 10.7 MiB usable)
`used` = `mallinfo().uordblks`, i.e. everything malloc'd; `cntg` is what one `realloc` could still get.
| scenario point | used | peak | free | contiguous | tcache budget | masks |
|---|---|---|---|---|---|---|
| title / menu (rmMenu) | 3073K | 3073K | 7895K | 7868K | 3584K | 672K |
| rmHouse5Downstairs | 7871K | 7874K | 3097K | 2976K | 3584K | 672K |
| rmHouse5Upstairs | 7930K | 7936K | 3038K | 2912K | 3584K | 672K |
| **rmPoliceHQFloor1 (worst)** | **9476K** | **9518K** | **1492K** | **860K** | 2272K (auto-shrunk from 3584K) | 426K |
The game runs **~1.4 MB from the edge** in the heaviest room measured, and the contiguous figure (860 KB) is what
matters: that is a single byte-count away from the 800 KB request that killed it. The budget now shrinks the texture
cache (3584K -> 2272K) and the mask cap (672K -> 426K) automatically at that point instead of pressing on.

### Heavy-room sweep (tools/perf_sweep, 9 heaviest rooms + Menu, 30 fps locked, scratchpad sp/v23 and sp/v23old)
Because `HM_EMU16` changed, the v2.1 / v2.2 tables are not a like-for-like baseline: they were measured with 512 KB
of heap that the DSi does not have. So the sweep was run **twice from this same tree with the same sweep file**, once
with the corrected heap and once with `-DHM_OLDHEAP` (the old 0x02F00000), which isolates "what v2.3 costs" from
"what the honest heap costs".
| room | C avg v2.1 | C avg v2.3 @old heap | C avg v2.3 | C max v2.1 | C max v2.3 @old heap | C max v2.3 | fps |
|---|---|---|---|---|---|---|---|
| PoliceHQFloor3 | 20.9 | 20.4 | 20.6 | 41.6 | 53.6 | 46.5 | 30.0 |
| House3Downstairs | 16.7 | 17.3 | 17.4 | 31.3 | 30.9 | 31.1 | 30.5 |
| House3Basement | 14.6 | 16.7 | 16.8 | 39.8 | 28.2 | 28.3 | 30.5 |
| BossClubFloor3 | 13.7 | 15.1 | 16.6 | 23.2 | 31.9 | 25.0 | 30.5 |
| ArcadeUpstairs | 15.2 | 16.6 | 16.2 | 34.9 | 37.4 | 36.7 | 30.5 |
| House4Upstairs | 15.9 | 15.1 | 15.6 | 35.0 | 23.8 | 29.4 | 30.5 |
| PoliceHQFloor1 | 14.5 | 15.3 | 14.6 | 35.0 | 39.1 | 37.4 | 30.5 |
| HospitalTopFloor | 12.9 | 13.3 | 12.5 | 25.5 | 34.6 | 24.2 | 30.5 |
| MansionMainHall | 10.7 | 12.5 | 12.5 | 26.8 | 31.1 | 29.9 | 30.5 |
**The corrected heap costs essentially nothing**: old heap vs corrected, same code, same scenario, C avg moves by
-0.8 .. +1.5 ms (6 of 9 rooms within +-0.5) and C max is equal or *better* in 7 of 9. Against the v2.1 published
column the C avg deltas are -0.8 .. +2.1 ms, but that is a different run by a different agent with its own generated
sweep file, and v2.2 already noted +-2 ms of cross-run spread from the governor sitting one q lower or higher; the
only like-for-like A/B here is the old-heap column. **fps is 30.0-30.5 in every room in both runs** and late frames
are unchanged (PoliceHQFloor3 10 vs 14, every other room 0-1), so nothing user-visible was lost.
Blood and corpses are alive throughout: per-room `body` 1-4 and `cos` 9-29, with `BloodPool`, `BloodDrop`,
`BloodSplat`, `BloodSmoke`, `DeadBody`, `Debris` and `SmokeHit` all in the top object / draw-cost lists.

### The sweep also proves the point about v2.2
`dlc` in the sweep's MEM field reaches **`2048/256/6144`**: in the mask-menu / dialogue rooms **`gm_dl_hud` really does
grow past 4096 ops**, which under v2.2's doubling is a request for exactly `8192 * 100 = 819 200` bytes - the number
that failed. At that moment the sweep measures `peak10703K` of a 10956 K heap with **`cntg104K`**. The v2.3 x1.5
growth asks for 614 400 instead, and if even that fails the op is dropped.
And the allocation failures are not hypothetical: the normal sweep records **49** of them on the corrected heap and
**17** on the old, over-generous one, with **0 aborts** in both. So v2.2 was not "fine in melonDS" - the failures were
already happening there too, they just had not yet landed on the one grow site that indexed a NULL pointer.

### Honest / still risky
- **Real DSi: nothing measured on hardware.** The heap arithmetic is now right (`__eheap_end`), but melonDS still has
  no cache model, and the user's actual save / route reaches rooms these scenarios do not.
- `GM_RAM_MARGIN` (768 KB), `GM_ROOM_RESERVE` (1.25 MB) and the 384 KB texture-cache floor were chosen from the
  measurement above, not swept.
- The `gm_collide.c` query now clamps its candidate loops against `g_out`'s real capacity, which costs one register
  compare per candidate on a hot path. It is in the sweep numbers, but it was not isolated.
- `gm_fatal` on a boot-time allocation failure is a message, not a recovery. If `hm.pak`'s directories do not fit,
  the game cannot start at all — that has never been observed.
- Not re-run: the PC `HM_STATEHASH` differential, and the 3DS build (`gm_perf_mem.c`'s 3DS branch returns fixed
  figures, so the 3DS keeps its old fixed budgets).

## v2.4 FIX (FIX agent, 2026-11-07) — missing dialogue face, slow motion, minimap removed
Three user-reported problems, done one at a time, each rebuilt and verified in melonDS before the next.
Own BUILDDIR `build/nds_fx`. No `gm_perf_gov.c` change (v1.9 ROOMS blood / corpse rules and GOV_QMIN intact),
no v2.3 OOM hardening or budget touched, no hunk marked `/* from user tree 2026-11-05 */` changed except the
one in `main.c` that task (2) is about (HM_MAX_STEPS, see below). Blood, gore and corpses untouched (the final
sweep still shows `body` 1-4 and `cos` 10-28 per room with BloodPool / BloodSplat / DeadBody in the top lists).
Files: `runtime/plat_nds.c`, `runtime/main.c`, `runtime/gm_core.c` (one global), `runtime/gm_perf_spikes.c`
(one PERFLOG field). New A/B flags: `-DHM_MINIMAP` (bring the minimap back), `-DHM_MAX_STEPS=2` (v1.8 cap back),
`-DHM_SLOWTEST=N` (measurement only). The existing `-DHM_NO_SPIKES21` / `-DHM_NO_DEADHUD` / `-DHM_OLDHEAP` still work.

### (1) The dialogue portrait was never drawn — v2.1's deferral, and exactly why
Repro: `NITROFSDIR=nitrofs_dlg` (`HM_GOTO=30:rmTutorial`), bottom screen of the frame dumps. Panel + text
correct, the slanted panel a flat gradient, no face, for the whole run.
Cause, pinned from the v2.1 instrumentation before touching anything: the PERFLOG said `dlgimg60` (a portrait
rebuild wanted on all 60 of 60 drawn frames) with `mo(... img0 ...)` (no time ever spent in the rebuild), and
`mo_img_ok` therefore never reached 1. The v2.1 deferral in `mo_frame()` read
```c
static int defer; static uint32_t dkey;
if (dkey != key) { dkey = key; defer = 0; }                                  /* <-- reset BEFORE the test */
if (frame_lines_used() + mo_build_lines > FRAME_DL_LINES && ++defer <= 4) return;
```
`key` is the portrait's sprite frame ^ colour ^ quad size, and a **dialogue portrait is animated**, so `key`
changes nearly every frame. The counter was reset before it was tested, `++defer` was always 1, and the
"at most 4 frames" deferral became permanent. `mo_frame()` runs from `dt_frame()` in the vblank, i.e. always
past `FRAME_DL_LINES`, so the condition was always true and the image was never built; the OBJs stay hidden
while the image is not ready, hence the empty gradient. v2.1 never saw it because the sweep only exercised the
MASK COLUMN, whose `key` is stable (there the counter does bound the deferral at 4 frames, as intended).
NOT the cause, checked and ruled out: v2.3 OOM (`oom0` in the same log, and the 576 KB `mo_fc_px` face cache
allocates fine), and the v2.0 palette / VRAM F-G change (the panel, the text, the sub-OBJ path and `VRAM_D_SUB_SPRITE`
are all correct — only the image content was missing).
Fix (`plat_nds.c`, `mo_frame()` + a new `mo_fc_has()` peek):
- the counter now counts CONSECUTIVE deferred frames and is never reset by a new key, so the deferral is
  bounded at 4 frames whatever the image does;
- the DIALOGUE portrait is not deferred at all. It must appear in the same frame as its panel and text, and
  its cost is already bounded by the 16-entry `mo_fc` face cache. The mask column, which is what v2.1 actually
  measured (the S 20-26 ms frames of PoliceHQFloor1 / House4Middle / House3Downstairs / SwatDownstairs), keeps
  the deferral unchanged;
- a face-cache HIT is never deferred either: that path is a 36 KB memcpy, not a software raster.
`gm_perf_spikes.c` gained `df<n>` (deferred rebuilds) in the `mo(...)` PERFLOG field.
Verified: the hobo portrait is back, animated (mouth moving between dumps), correctly placed in the slanted
panel. Dumping every 2 frames across the panel's slide-in (e00300..e00306) shows the face sliding in WITH the
panel, not after it. Cost after the fix: `dlgimg` falls from 60/60 to 4/60 (the face cache now does its job
because the build actually happens), `mo(img)` 2.5 ms per frame averaged over the dialogue window.

### (2) Slow motion — the logic clock was the draw clock
User: "que los FPS queden en 30 sin que se ralentice el juego ... debe ser igual de rapido".
`main.c` ran `steps = plat_vblanks_elapsed()` and then clamped it to `[2, HM_MAX_STEPS]` with HM_MAX_STEPS = 2
(v1.8 / user tree). The upper clamp equals the 30 fps draw lock, so a room that could not afford 2 logic steps
per drawn frame ran FEWER THAN 60 STEPS PER SECOND, i.e. the simulation itself slowed down: 2 steps per 50 ms
frame = 40 steps/s = 2/3 speed. That is the slow motion.
Change (allowed by the brief; it is the one user hunk that had to move): **HM_MAX_STEPS is now 4 and it is a
runaway guard, not the operating point.** `steps` stays exactly the number of vblanks the previous frame
consumed, so game time tracks real time and can never run fast either (it is measured, not assumed); only the
last step of the batch draws, so the price of a heavy frame is paid by DROPPING DRAWN FRAMES (30 -> 20 -> 15
fps) instead of by slowing the game. Past 4 steps (a frame of ~67 ms) the missing time is written off rather
than chased, so a one-off stall cannot start a catch-up spiral. `-DHM_MAX_STEPS=2` restores v1.8.
Audio: `plat_music_update()` is called from `gm_audio_update()` once per LOGIC step, so the compressed ring is
topped up 60 times a second again instead of 40-44 — the music timing gets *better*, not worse. `plat_ticks_ms()`
was already vblank-based.
Instrumentation: new `gm_logic_steps` (gm_core.c) and `st` in the PERFLOG `PF` line, sampled on the same vblank
boundary as `v`, so `steps/s = st * 60 / v` and `drawn fps = 3600 / v` are exact.
Measured (melonDS, tools/perf_sweep, the v2.3 sweep file, first window after each room change dropped):
*Default build, nothing added:* **60.0 logic steps/s in all 10 rooms, 30.4-30.5 drawn fps**, late frames 0-4.
*With `-DHM_SLOWTEST=250` (250 scanlines burnt per drawn frame, a stand-in for a real DSi being ~1.4x slower
than melonDS), old cap vs new:*
| room | steps/s cap2 | fps cap2 | steps/s cap4 | fps cap4 |
|---|---|---|---|---|
| Menu | 47.1 | 24.0 | 60.0 | 23.1 |
| House3Basement | 51.6 | 26.2 | 59.9 | 24.2 |
| House3Downstairs | 54.3 | 27.6 | 60.2 | 26.1 |
| House4Upstairs | 56.4 | 28.7 | 60.1 | 27.2 |
| HospitalTopFloor | 58.4 | 29.7 | 60.0 | 29.6 |
| PoliceHQFloor1 | 57.8 | 29.4 | 60.1 | 28.4 |
| PoliceHQFloor3 | 43.9 | 22.3 | 59.9 | 21.9 |
| BossClubFloor3 | 57.0 | 29.0 | 60.1 | 26.2 |
| MansionMainHall | 59.1 | 30.0 | 60.0 | 30.0 |
| ArcadeUpstairs | 51.6 | 26.2 | 60.0 | 24.7 |
So under load the old build played at 73-98 % speed (that is what the user saw) and the new one plays at
exactly real time, buying it with 1-3 dropped drawn frames per second. Note the drawn fps is *lower* in the
right-hand column on purpose: that is the trade the user asked for.

### (3) The minimap is gone (`-DHM_MINIMAP` brings it back)
`plat_nds.c` only. `MM_ON` is a compile-time 0, so the compiler drops every minimap branch and the code / data
are not compiled at all: `mmbuf` (41 KB) + `mm_cache` (18 KB) = **~60 KB of main RAM back**; `hud_minimap()`
(a walk of the whole instance list + the scaled dimmed floor copy + the view rectangle + the player / enemy /
weapon dots) and the v2.0 MERGE VHS `vhs_post()` pass (chroma bleed, scanlines, tracking band, snow, REC / PLAY
/ timestamp glyphs) are gone (`pf_sub[1]`, 0.9-2.3 ms per refresh, one refresh per 8 HUD lists); per drawn frame
the three-pass tile order (background -> minimap -> GUI) collapses back to the plain one-pass op order, and no
tile is force-re-rendered just because the minimap under it was refreshed. The dead `hud_mmpend` path went with
it. No VRAM was involved - the minimap was composed in main RAM into the shared bottom-screen bitmap.
Nothing had to be re-centred: the minimap was an opaque overlay ON TOP of the stretched GUI, and the only layout
rule that mentioned it (`mm_w_dyn`) narrowed the MINIMAP to keep clear of the score / combo text, not the other
way round. Removing it simply uncovers the backdrop.
Verified by an A/B pair of frame dumps from the same l2 scenario, one build with `-DHM_MINIMAP` and one without:
gameplay HUD, death screen ("YOU'RE DEAD!" + "R TO RESTART!"), mask select, dialogue and pause are **pixel-for-
pixel in the same places**, the only difference being the absent REC / PLAY box in the top-left corner.

### Final state (melonDS, default build, same sweep file as v2.3)
| room | C avg v2.3 | C avg v2.4 | C max v2.3 | C max v2.4 | fps | steps/s |
|---|---|---|---|---|---|---|
| PoliceHQFloor3 | 20.6 | 19.5 | 46.5 | 45.9 | 30.4 | 60.0 |
| House3Downstairs | 17.4 | 17.2 | 31.1 | 37.9 | 30.5 | 60.0 |
| House3Basement | 16.8 | 14.7 | 28.3 | 30.1 | 30.5 | 60.0 |
| BossClubFloor3 | 16.6 | 15.3 | 25.0 | 26.1 | 30.5 | 60.0 |
| ArcadeUpstairs | 16.2 | 16.2 | 36.7 | 30.7 | 30.5 | 60.0 |
| House4Upstairs | 15.6 | 15.6 | 29.4 | 28.1 | 30.5 | 60.0 |
| PoliceHQFloor1 | 14.6 | 15.3 | 37.4 | 37.6 | 30.4 | 60.0 |
| HospitalTopFloor | 12.5 | 12.4 | 24.2 | 22.9 | 30.5 | 60.0 |
| MansionMainHall | 12.5 | 12.2 | 29.9 | 31.4 | 30.5 | 60.0 |
Averages equal or slightly better (the minimap's CPU is what came back); the C max moves are within the +-2 ms
cross-run spread v2.2 already documented. Default `make` builds; the l2 smoke ROM boots and runs the title at
30.5 fps and rmHouse5Downstairs / rmHouse5Upstairs / rmPoliceHQFloor1 at 30.5 fps with 0 late frames.

### Unverified / honest
- **Real DSi: nothing measured on hardware**, as in every section since v2.1. melonDS has no cache model, so
  the slow-motion threshold on hardware is reached earlier than here; `-DHM_SLOWTEST=250` is a stand-in for it,
  not a model of it.
- `HM_MAX_STEPS = 4` was not swept. 4 was chosen because the worst measured frame is ~46 ms (3 vblanks) and 4
  covers ~67 ms; a room that genuinely needs more than 4 steps per drawn frame will still lose time (by design).
- The frame-drop behaviour was only exercised through `HM_SLOWTEST`; no real room in the sweep needs more than
  2 steps on the default build, so the 20/15 fps paths are measured only under the artificial load.
- Task (1): the dialogue portrait is now rebuilt without any frame budget. In a room where a dialogue runs
  *during* carnage (the PoliceHQFloor3 sweep case) that is up to 7.4 ms on the frames where the face image is
  not in the 16-entry cache. With (2) in place that costs a drawn frame, not game speed, which is why it was
  judged the right trade — but it was not measured in isolation.
- Task (3): no pixel diff of the pause screen against a pre-change build of the *same* frame (the runs are not
  frame-identical); the comparison is the A/B dump pair described above.
- PC `HM_STATEHASH` differential not re-run. No gameplay/logic file was changed except `main.c`'s step count
  and one counter in `gm_core.c`.

## v2.5 AUDIT (AUDIT agent, 2026-11-11) — full-game pass (IN PROGRESS, updated as things are confirmed)
Scratchpad `au/` (run.sh = PC harness runner, sw.sh = melonDS sweep in chunks of 22 rooms, own BUILDDIR build/nds_au,
sheet.py = contact sheets of the dumps, p1b/e2/e4.txt = HM_AUTO chains, sweep_ds.txt = 113 rooms, sweep_gun.txt).
### PC harness, observed
- Room-entry sweep (HM_SWEEP, 109 rooms of gen_sweep `--set main` + rmCredits/rmRewind/rmBikeEnding/
  rmHospitalTransition): every room loads and runs, exit 0, no error line. Dark dumps (Tutorial, Dream1-3, Hideout,
  SecretSewer, Sequence12c) are the original lighting / TV static, not black screens.
- Story chains, all reach the next room in order (HM_AUTO / HM_CHEAT, kills + teleports):
  rmTutorial -> rmPart -> rmDream1 -> rmSequence1 (phone + package box) -> Downstairs -> rmChapter -> Trainstation
  Entrance/Downstairs/Entrance -> rmAlley -> rmScore -> rmScoreDetails -> rmStore1 -> rmInterlude -> rmSequence2 ->
  rmChapter -> Apartment1 -> score -> rmPizzaHut1 -> rmSequence3 (au/p1b.txt);
  rmSequence3 .. rmBar2 -> rmPart -> rmDream3 (lvla/auto_chain.txt); rmDream3 -> rmSequence9;
  ch 9-13 (lvlb c8/c9/c10/c11b/c13b incl. hospital + PoliceHQ -> rmSequence14);
  rmChapter(SHOWDOWN) -> MansionEntrance -> MainHall (boss, phone) -> Balcony -> rmCredits (START skips) -> rmPart ->
  rmRewind -> rmMCBar -> rmMCChapter -> rmNoodleShop -> score -> rmMCSequence2 -> Arcade Down/Up/Down -> score ->
  rmMCSequence3 -> rmPhoneHomEntranceBiker (au/e2.txt); rmMCSequence4 -> rmMCChapter -> rmJanitors (manhole) ->
  rmHideout (5 questions) -> rmJanitors -> rmBikeEnding (au/e4.txt); BossClub 1/2/3 and back -> score (au/e1.txt).
  NOT chained: rmPhoneHomUpstairsBiker (CEO / hack / Jacket fight), rmSecretSewer / rmOldHotel, rmBoss2.
- "Brickell Metro Station" on the bottom screen of other rooms in sweep dumps = sweep artefact (objEffector keys the
  address on global.sequence, which a direct room jump never updates).
### BUG FOUND + FIXED: texture cache collapsed to its 384 KB floor for the rest of a session (v2.3 budget)
`gm_free_contig()` was the sbrk headroom only. The break never moves back, so after one heavy room (peak ~9.9 MB of
10.7) it stays at 130-170 KB while malloc's free list holds 3-4 MB. `gm_mem_low()` was then true on every frame:
`gm_mem_tick()` cut the texture cache 256 KB per frame down to 384 KB and every preload returned early. Seen in the
full melonDS sweep (`MEM free3741K cntg168K ... tc292K/384K msk128K`): rmApartment1Upstairs / rmApartment2Upstairs
re-decoded the 512 KB floor tileset in gameplay (C 115 / 137 / 127 ms frames, `lz1/512K/1028`), lots of ` MISS`.
Fix (`runtime/gm_perf_mem.c`, A/B `-DHM_NO_CONTIGPROBE`): gm_free_contig() = max(headroom, largest size of a 2 MB..
256 KB ladder malloc() can really hand out), probed at room switches / emergencies and every 16th frame while the
headroom is under 1 MB. The v2.3 hardening itself is untouched.
### Test-only additions
`gm_perf_gov.c` sweep command `god:1` (enemy bullets skip past the player: sustained gunfights); `gm_lvl_a.c` /
`gm_lvl_c.c`: HM_TESTENV ROMs read HM_AUTO / HM_AUTOA from nitro:/testenv.txt (16 KB line buffer).
