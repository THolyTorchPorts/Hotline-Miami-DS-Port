# Hotline Miami DS / DSi

Native **Hotline Miami** port for **Nintendo DS and Nintendo DSi** (hybrid ROM, `unitcode=0x02`), developed by **the holy torch** and built with **BlocksDS**.

> Original game created by **Dennaton Games** and published by **Devolver Digital**.

## Features
- **Single hybrid ROM (`HotlineMiamiDS.nds`):** automatically detects hardware and memory on boot (`16 MB / 133 MHz` on DSi, `4 MB / 67 MHz` on original DS).
- **Stable 30 FPS on Nintendo DSi:** 60 Hz logic simulation with rendering locked at 30 FPS, tested on heavy combat levels such as *Police HQ / Assault*, *House 5*, and *Boss Club*.
- **ARM9-optimized engine:**
  - Hot functions placed in **ITCM** (32 KB), optimized line-of-sight checks, compact `uint16_t` A* pathfinding, and automatic load-adaptive rendering.
  - Dynamic memory management with banded floor loading and adaptive caches to fit within the 4 MB RAM of an original Nintendo DS.
- **Full dual-screen adaptation:** audio, dialogues, mask selection, and campaigns adapted for both screens.

## Controls
| Input | Action |
| :--- | :--- |
| **D-Pad** | Move / navigate menus & mask select |
| **Touchscreen (Stylus)** | Aim *(relative touchpad mode)* |
| **R** | Attack / shoot · Execute downed enemies · Restart level upon death *(release and press R again)* |
| **L** | Interact / pick up and throw weapons |
| **A** | Confirm in menus / select mask / advance dialogues *(does not attack during gameplay)* |
| **B** | Back / cancel in menus |
| **START** | Pause *(also available on the death screen)* |

**Bottom-screen touch buttons:**
- `LOOK` — Look further *(equivalent to Shift on PC)*.
- `SKIP >>` — Skip dialogues and cutscenes.
- `RESTART` — Quick restart upon death.

## How to Run
- **Nintendo DSi / 3DS (recommended):** copy `HotlineMiamiDS.nds` to your SD card and launch it via **TWiLight Menu++** in **DSi mode** (`133 MHz / 16 MB`).
- **Emulators:** tested on **melonDS 1.1** (DSi mode and DS mode). Use **DSi mode** for the full 30 FPS experience.

## Technical Limitations
- **Nintendo DSi (16 MB / 133 MHz):** optimal experience at a stable 30 FPS.
- **Original Nintendo DS (4 MB / 67 MHz):** playable, though framerate drops below 30 FPS in heavy scenes and floors render at lower resolution to fit in 4 MB RAM *(real game speed is preserved—no slow motion)*.
- **Reduced cache on DS (4 MB):** occasional card/ROM reads may occur when switching rooms or in large areas to keep memory free.

## Building from Source
Requires **BlocksDS** (`arm-none-eabi-gcc` + `ndstool`).

### Preparing `nitrofs/` (Required Assets)
The `nitrofs/` folder (`hm.pak` and `music/*.adp`, ~62 MB total) is not stored directly in this Git repository to keep the repo lightweight and clean. To compile or modify the project:

1. Download `HotlineMiamiDS.nds` from the latest [Release](../../releases) and place it in the root of this repository.
2. Extract the embedded `nitrofs/` filesystem from the ROM using `ndstool`:

   ```bash
   ndstool -x HotlineMiamiDS.nds -d nitrofs
