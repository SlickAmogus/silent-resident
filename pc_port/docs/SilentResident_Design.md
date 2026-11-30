# Silent Resident: design

Branch `silentresident` (forked from pc-port at fa4c99385). You play as Jill Valentine with Resident Evil 1's exact mechanics, ported from the RE1 PC decomp, inside Silent Hill 1.

- Silent Hill supplies the levels, enemies, collision, physics, damage values, scripts, camera and ambience.
- RE1 supplies Jill's model and animations, tank controls, RE aiming and guns, limited ammo, the 8-slot inventory, the item box, herbs and mixing, ink-ribbon saves, and RE's menus, status screen, sounds, death screen and title.

Sources this design is built on:

| Source | What it covers |
|---|---|
| `C:/Claude/Duke3DRE/RESIDENT_DUKE_HANDOFF.md` | The Duke port this repeats |
| `work/recon_sh_player.md` (§ = section) | Player pipeline and hook plan |
| `work/recon_sh_render.md` | Drawing Jill through PsyCross |
| `work/recon_re1_formats.md` | EMD/EMW/TMD/TIM/PIX/IVM specs and the Joint_move port |
| `work/recon_re1_gameplay.md` | Every RE mechanic, with decomp addresses |
| `work/recon_sh_items.md` | SH inventory, saves and the item map |
| `work/recon_sh_camera_audio.md` | Camera tiers, audio and the TIM-to-GL path |

All `work/` paths are under `C:/Claude/silenthill-RE/`. The shared API is `pc_port/src/silentresident/sr.h`. Module work orders are in `C:/Claude/silenthill-RE/work/modules.json`.

## Status (2026-11-30): demo, zombies, cameras

- **Merged pc-port** up to `c42eed19f` (ray tracing, launcher), PsyCross `de7a586`.
- **Demo (`sr_demo`, default 1):** New Game boots `map3_s03` at point 26, the door landing of Room 302 (the Otherworld hospital's save room). It skips the opening movie, keeps the flashlight and radio on, and gives an RE loadout (`sr_demo.c`): Beretta, 30 clips, shotgun, 14 shells, a green herb and ribbons carried, with spares in the box. The config's own `map` is left alone.
- **RE zombies (`sr_zombie.c`, `sr_zombies` per room, default 3, 0 = off):**
  - EM1100/EM1101/EM1111 are optional files. If EM1100 is missing, zombies are off and SR stays on.
  - Each zombie owns a top `npcs[]` slot as `Chara_Chicken`, so SR targeting, SH's bullet ray, collision and radio static all see it. It sets no `npcFlags` bit, and `g_PcNpcDebugSpawned` keeps kills out of the savegame.
  - The state machine is ported from `Zombie.cpp`. It covers chase, spin-to-face, idle and shamble, knock-down every 3-5 handgun hits, the hit reactions, shotgun leg-shots that make crawlers, the 1-in-4 get-up, head explosions (shotgun close, Python level), and grab and bite with Jill driven by the zombie's DAMAGE bank and mashing to break free.
  - Rooms come from `mapRoomIdxGet` cells. Save rooms (any `SysState_SaveMenu1` event) never get zombies. Zombies spawn at the room's SH spawn points and map points, jittered and floor-checked. Counts of the living persist per map visit.
  - Console: `sr zombie [spawn|clear]`.
  - Verified unattended: spawn, sight, chase, grab, 6+4 bites, RE death and death screen. Not yet played by hand: shooting zombies, crawlers, multi-room spawning.
- **Cameras:** SR starts on Classic. F9 / R3 cycles TPS, OTS and FPS for the session only, with nothing saved. Tank controls and the classic binds stay in every style. The alternate cameras follow Jill's turns, her head (joint 1) is hidden in FPS, and death falls back to the game camera.
- **Pool slots:** Jill moved from 301 (shared with `pc_menu_image`) to 304. Zombie skins use 305-307.

## Status (2026-10-12)

**Works (built and smoke-booted; gameplay beyond the intro not yet verified in play):**
- Gate: `silentresident=0` logs only `[SR] disabled by config`. With RE1 data missing SR stays inactive and, by code, opens no audio device and leaves control_2d and the camera style alone (not run yet).
- Boot with SR active: CHAR11/W10/W12/W13 load from `re1_path`, Jill registers in hires slot 301, the RE title splash shows, and the intro runs with Jill as a puppet. The SR audio device is armed at init and opens on the first RE sound, after the game's SdInit (the 25 s no-input smoke opened none).
- M1, implemented: tank controls, the gun states 0x12–0x18 (Beretta, shotgun, Python with its own reload frame 0x1C), RE HP and the death stages. While Jill is dying, SH events, menus and saves are blocked.
- M2/M3, implemented: status screen, item conversion and the key mirror, herbs and mixing, the item box at save points, ink ribbons (spent on a completed write), the sidecar plus the R9 write-back, the autosave twin, the RE death screen and the RE title.

**Untested in play (code only, built clean):**
- Typewriter save then load, with and without the sidecar, and an SR save loaded with `silentresident=0` (R9 write-back).
- Ribbon accounting: cancelling the SH save screen, several saves in one visit, refusing a save with no ribbon (it is refused silently, with no on-screen message yet).
- Death next to a notebook or door. The Python reload timing. Story props (phone, baby) drawn in cutscenes under SR.
- Enemy grabs (R3), the shotgun pellet path (R4), and BGM ducking.

**Milestones remaining:**
- M3: an on-screen notice when a save is refused; checking the item viewer (IVM) against RE1.
- M4: tier-1 tripod cameras (`sr_fixed_cam`), tier-2 authored shots, the RE 8-row typewriter screen (which would replace the SH save screen and the silent refusal), casings and the pickup glint (including the Python's frame-0xC casing), the KAGE blood decal, the death corpse spin, the knife (W11) and the Python model (W14), DAMAGE banks, and interpolating the drawn yaw (R6).

---

## 1. Goals

1. **Jill replaces Harry visibly and mechanically.**
   - Her model is CHAR11.EMD, drawn through the PSX-native GTE path.
   - Her animation is an exact port of Joint_move on the BODY and W10/W12/W13 banks.
   - Controls are RE tank controls at 30 Hz: walk, run, back-step and turn in place, with RE's exact turn rates and speed tables.
   - Guns use behaviours 0x12–0x18: raise, hold, aim up or down, fire on the original frames, lower, and reload from the largest stack.
2. **SH stays the world.**
   - Harry's collision body, gravity, steps and wall slide are kept. Jill drives them.
   - Hits go through SH's own trace and damage (`func_8008A0E4`), so enemy reactions are native.
   - Damage to Jill uses SH's damage values, converted to RE's 96 HP. There is no doubled damage.
3. **RE item economy.**
   - 8 slots, a 48-slot box, stacks capped at 250, and herbs that never stack.
   - Mixing and combining follow the decomp's combine tables, and healing uses its heal table.
   - Ink ribbons are spent at SH save points.
4. **RE presentation.**
   - The status screen (ECG, USE/CHECK/COMBINE), item box, prompts and messages, death screen and title.
   - All of it is drawn at native 320x240 in the GL overlay. No OT primitives are used for UI.
5. **Off switch.** With config `silentresident=0` the game behaves byte-for-byte like pc-port. With the switch on but RE1 data missing, it also falls back to pc-port and logs once.
6. **No proprietary data in git.** RE1 files are parsed in C at runtime from `re1_path`. No converted assets are committed (§4).

Non-goals for now:
- RE enemies.
- RE rooms or backgrounds.
- The RE map/file/radio tabs.
- Chris.
- Poison.
- Knife melee and the Python. These come after M3, but the code paths stay table-driven so they can be added later.

## 2. MVP scope by milestone

Each milestone must build and be playable. Work proceeds in priority order inside each milestone.

### M1: Jill visible and animated, with tank controls and shooting (the gate for everything else)
1. Load CHAR11.EMD, W10.EMW, W12.EMW and W13.EMW from `re1_path`. Register Jill's skin into virtual hires pool slot 301 (zero VRAM).
2. Draw Jill in place of Harry with the cloned lit GTE chain: fog, lighting and depth like Harry, plus the fog veil quad. Harry's skeleton keeps animating invisibly, because the camera, flashlight and the fog depth reference read it.
3. Run the RE pad, walk, run, back-step, turn, idle and breathing loop, with Joint_move and blends.
4. Write the SH motion contract (rotation, heading, speed) so `func_8007C0D8` moves the body through SH collision.
5. Run the gun state machine 0x12–0x18 with the Beretta and shotgun:
   - fire frames 5 (and 7/9 for the shotgun);
   - SH hit dispatch;
   - auto-target over `g_SysWork.npcs`;
   - reload from inventory.
   The inventory API comes from the items module (only its inventory core is needed for M1). SH's own Cybil handgun award becomes BERETTA 15 through H14. For testing, console `sr give` adds clips and shells.
6. RE HP: intercept SH damage, play the RE hurt anim (BODY 1), and run death stages 0–2 (BODY 4 and the slide), then hand off to SH GameOver.
7. Play RE SFX for footsteps, guns, reload and death, and mute Harry's voice, footsteps and gun sounds.
8. Suppress PC side channels: quick turn/heal/cycle, TPS/OTS/FPS styles, PlayAs and the crosshair. The camera style is forced to Classic at runtime without saving it, so config.cfg keeps the user's choice. control_2d needs no override: its only reads are in the None/Combat movement path, which `Sr_PlayerTick` replaces.

### M2: status screen and items
1. Status screen in the overlay:
   - frame, tabs, 8 slots and icons;
   - quantities and the equipped box;
   - portrait and ECG;
   - the USE/CHECK/COMBINE window and its animation;
   - fades;
   - CHECK descriptions shown in the message engine.
2. Conversion of SH items to RE items (§6):
   - the pickup prompt "Will you take the X?";
   - scripted awards;
   - key items mirrored into SH `items[]` so doors and scripts are untouched;
   - USE on a key against SH item triggers.
3. Herb mixing and healing, the heal sweep, ammo loading and stack merging.
4. The item box at SH save points, through the station prompt.
5. Persisting RE state:
   - a sidecar file keyed to SH memcard saves and quicksaves;
   - an autosave twin;
   - a fallback that rebuilds RE state from SH `items[]`.

### M3: typewriter, death and title
1. Ink ribbons:
   - start with 3 (configurable);
   - grant 3 on the first visit to each save location;
   - "Will you use the INK RIBBON?" hands over to the SH save screen. The ribbon is spent when the memcard write completes (RE1 STATE_PERFORM_SAVE), so cancelling costs nothing, and each further save in the same visit costs one more.
2. The RE death display (stage 3: YOU DIED wavy strip and fades) and the RE title (TITLE.PIX with PRESS ANY BUTTON, then NEW GAME / LOAD GAME). These route back to the SH main menu with the matching entry preselected. A title splash also shows on boot (`sr_title=1`).
3. The item viewer: IVM rendered offscreen in the overlay with the 64-step intro. The fallback is an enlarged icon.
4. Optional RE BGM: `bgm_00` indoors and `bgm_13` outdoors, with SH BGM ducked.

### M4 and later: fixed cameras and polish
- **Tier-1 tripod cameras** (recon_sh_camera_audio D1). This adds a `camera` module, a hook after `vcMoveAndSetCamera`, and the `sr_fixed_cam` config key.
- **Tier-2 authored shots.**
- **Other features:**
  - the RE 8-row typewriter screen;
  - casings and the pickup glint;
  - the KAGE blood decal;
  - the corpse spin in the death scene;
  - the knife (W11) and the Python (W14) for the hunting rifle;
  - DAMAGE banks from an RE enemy EMD.

## 3. Architecture

```
user's RE1 install (re1_path) --fopen--> re1data (parse EMD/EMW/TMD/TIM/PIX/IVM, decode RGBA)
                                            |                         |
                                  jill (Joint_move, rig,      ui (GL overlay textures,
                                  GTE emit, pool slot 301)    message engine, death/title)
                                            ^                         ^
 SH input -> control/core (pad, 30 Hz clock, behaviours, guns, HP, death) <-> items (inventory,
              |  motion contract -> Harry body -> SH collision            menus, pickups, box,
              |  shots -> func_8008A0E4 (SH damage)                        ribbons, persistence)
              v
            audio (own SDL mixer for RE wavs; filter on Sd_PlaySfx)
```

- **One header, one owner per symbol.** `sr.h` declares every cross-module type, global and function, and names the owner of each. Modules own disjoint files under `pc_port/src/silentresident/`. CMake's `GLOB_RECURSE CONFIGURE_DEPENDS` on `pc_port/src` already picks them up.
- **Hooks are thin.** Every SH-side change is a 1–3 line `if (Sr_Active() ...)` call into an `Sr_*` entry point (§7). The SR logic lives in the module files. This keeps the decomp files diffable and makes `silentresident=0` provably inert.
- **PSX-native rendering.** The handoff recommended checking the PSX-native route first, and the render recon proved it.
  - RE1 TMD primitives are stock PSX GT3.
  - RE1's PC rotation math equals Psy-Q `RotMatrix`/`MulMatrix0` within 2 LSB (formats §5.3).
  - SH characters are emitted by a C clone of SH's lit chain (`pc_wide_lm_draw.c`), which the jill module copies.
  - The texture uses a hires-pool virtual slot rather than VRAM, because no free 128x256-word block exists in SH VRAM.
- **UI uses the GL overlay only.** It is drawn from `DbgOverlay_Render`, using the `pc_confirm_dialog.c` recipe. Textures are decoded from RE1 TIM and PIX files on the game side and uploaded lazily on the GL side.
- **A 30 Hz RE clock.**
  - `Sr_FrameBegin` turns SH's `g_DeltaTime` into whole RE ticks.
  - RE logic runs only in ticks.
  - SH reads the outputs every frame: speed per second, yaw and pose.
- **Freezing through SH's own mechanism.** While an SR menu is up, the code returns early from `SysState_Gameplay_Update` and sets `BgmStatusFlag_Pause` with `g_PsxPresentLastFrame` (the rando-panel and GamePaused pattern). It does not invent a parking scheme.

## 4. Runtime asset policy

- **Location.** RE1 files are read at runtime from config `re1_path`. The default is `<gamedata>/re1`, next to the exe, using the GOG layout `USA/...` contents: `Data/`, `Enemy/`, `Players/`, `Item_m2/`, `Sound/`. Lookups are case-insensitive.
- **What `SrData_Init` checks.** It verifies the M1 set: `Enemy/CHAR11.EMD`, `Players/W10.EMW`, `Players/W12.EMW` and `Players/W13.EMW`. It warns (but continues) for UI and sound files. If an M1 file is missing, `Sr_Active()` stays 0.
- **Never committed.** RE1 binaries, decoded images, wavs, and any converted or baked derivative. `.gitignore` covers `gamedata/re1/`, and the integrator adds it.
- **Committed as code.** Mechanics tables ported from the public decomp:
  - item max quantities, heal nibbles, combine recipes and icon indices;
  - UI draw rectangles, ECG waves, motion and frame numbers.
  - Short English UI strings: item names, descriptions and prompts as printed in the decomp source.
  If a stricter policy is wanted later, the strings can instead be read from the user's `ResidentEvil.exe` (it sits next to `USA/`) at the decomp's addresses. Only `sr_item_tables.c` and `sr_ui_text.c` would change.
- **Test data.** Developers can hardlink their own copy into `<build>/gamedata/re1`. The required list is `C:/Claude/Duke3DRE/Resident-Duke/tools/required-assets.json`. SR additionally uses `Players/W11.EMW` and `Players/W14.EMW` (M4) and `Item_m2/*.IVM` (M3), and all of these are optional.

## 5. Feature gate

- **Config keys.** The integrator parses these in `pc_config.c` and writes the `g_SrCfg*` mirrors in `sr.h`:

  | Key | Default |
  |---|---|
  | `silentresident` | 1 on this branch |
  | `re1_path` | empty |
  | `sr_scale_pct` | 100 |
  | `sr_fixed_cam` | 0 |
  | `sr_title` | 1 |
  | `sr_start_ribbons` | 3 |
  | `sr_debug` | 0 |

- **The gate.** `Sr_Active() = g_SrCfgEnabled && assetsOk && !(g_SysWork.sysFlags & SysFlag_DemoActive)`. Attract demos replay input against Harry's PSX machine, so they always run vanilla.
- **Every hook tests `Sr_Active()` first.** When it is false, no SR code mutates any SH state:
  - pool slot 301 is never registered;
  - the sidecar is never touched;
  - the audio device is not opened (`Sr_Init` returns early when disabled).
- **Runtime toggling is not supported.** `Sr_Active` is fixed per boot except for demos. Changing the key takes effect on restart, because RE state and SH `items[]` diverge mid-game.

## 6. SH to RE item map

The map is condensed from recon_sh_items §10, and the full table lives in `sr_item_tables.c`. There are three classes:

- **C, converted.** The item lives only in the RE inventory and never in SH `items[]`. SH `items[]` must never hold ids below 32, because `func_8004F190` indexes `D_80025EB0[id-32]`.
- **M, mirrored.** The item lives in RE (as `shId` plus a proxy `reId` for its icon/model) and also in SH `items[]` under its SH id. Door triggers, `Player_ItemRemove` probes and scripts therefore work unchanged.
- **S, system.** No RE slot. SH toggle flags only.

| SH id | SH item | Class | RE id (proxy) | Display | Notes |
|---|---|---|---|---|---|
| 32 | Health drink | C | 0x44 GREEN HERB | GREEN HERB | heals 1/3 (+32); mixable |
| 33 | First aid kit | C | 0x41 F.-AID SPRAY | F.-AID SPRAY | full |
| 34 | Ampoule | C | 0x46 MIXED HERBS (G+R) | MIXED HERBS | full; SH regen not emulated |
| 160 | Handgun | C | 0x02 BERETTA | BERETTA | loaded count = SH count |
| 192 | Handgun bullets | C | 0x0B CLIP | CLIP | SH pickup count (difficulty-scaled) |
| 162 | Shotgun | C | 0x03 SHOTGUN | SHOTGUN | +6 loaded |
| 194 | Shotgun shells | C | 0x0C SHELLS | SHELLS | SH count |
| 161 | Hunting rifle | C | 0x04 COLT PYTHON | COLT PYTHON | needs W14 bank (M4); until then it fires as the Beretta pose with SH rifle damage |
| 193 | Rifle shells | C | 0x0E MAGNUM ROUNDS | MAGNUM ROUNDS | |
| 128 | Kitchen knife | C | 0x01 COMBAT KNIFE | KNIFE | melee in M4 |
| 129, 132, 134, 135 | Pipe, hammer, katana, axe | C | 0x01 | – | knife owned: auto-taken, nothing granted, message "Jill doesn't need it." |
| 130, 133, 163 | Drill, chainsaw, Hyper Blaster | C | 0x06 / 0x0A | FLAMETHROWER / R. LAUNCHER | Next Fear only, low priority |
| 224 / 225 | Flashlight / radio | S | – | – | SH light button and radio flags unchanged |
| 226 | Gasoline tank | M | 0x0F (icon) | GASOLINE | a trigger item |
| 64–88 | All keys | M | proxies 0x33–0x3D key icons | SH key names (LOBBY KEY ...) | consumed by SH scripts via `Player_ItemRemove`, which calls H15 |
| 83, 84, 113 | Notes, receipt | M | file icon proxy | NOTE / RECEIPT | CHECK shows SH description text |
| 96–127 | Puzzle items (medallions, plates, bottle, liquid, stones ...) | M | thematic proxies (WOLF/EAGLE MEDAL, crests, jewels, EMPTY BOTTLE/WATER ...) | SH names | |
| 164–169 | Cutscene ids | – | – | – | never in an inventory |
| – | Ink ribbon | RE-only | 0x2F INK RIBBON | INK RIBBON | `sr_start_ribbons`, plus 3 on the first visit per save location |

Proxy ids must exist in RE's item table (ids 1..0x4D in recon_re1_gameplay §7). The items recon suggested ids above 0x4D (0x74.., 0x62..) for some keys and files. The items module verifies those against the decomp's `g_ItemNamePointers` and `g_ItemImageLookupTable`, and falls back to a proxy at or below 0x4D. Proxies only pick the icon and the IVM; the logic keys off `shId`.

If the RE inventory is full when a class-M item arrives, it goes to the box with the notice "X was sent to the item box." A key is never lost. An M item in the box is removed from SH `items[]` and re-appended when taken out (a raw append that skips the pickup counters).

## 7. Hook sites (integrator's checklist)

Line numbers are at fa4c99385. Lines marked "~" come from recon; the rest were verified for this document. The integrator wraps every hook as `#ifdef SH_PC_PORT ... #endif` and includes `"silentresident/sr.h"`.

| # | File:line | Exact intended change |
|---|---|---|
| H0 | `pc_port/include/pc_config.h`, `pc_port/src/pc_config.c` (defaults ~:93-109, parse next to `movement_original` ~:929) | Parse `silentresident`, `re1_path`, `sr_scale_pct`, `sr_fixed_cam`, `sr_title`, `sr_start_ribbons` and `sr_debug` into the `g_SrCfg*` globals, which are defined in `sr_core.c`. When `g_SrCfgEnabled`, force `control2d=0`. Also add `gamedata/re1/` to `.gitignore`. |
| H1 | `pc_port/src/main_pc.c` (after config load, gamedata path and PsyX init; before the main loop) | `Sr_Init();`. Add `Sr_Shutdown();` at exit. |
| H2 | `src/bodyprog/sys/game_main.c` MainLoop, ~:2375 (after the PC input post-processing: console swallow, `Pc_ExtraActionsUpdate`, `Pc_RearLookUpdate`), before `g_GameStateUpdateFuncs[gameState]()` ~:2460 | `if (Sr_Active()) Sr_FrameBegin();` |
| H3 | `src/bodyprog/events/game_sys_states.c:430` (first statement of the `SH_PC_PORT` block in `SysState_Gameplay_Update`, before the rando panel) | `if (Sr_Active() && Sr_GameplayFrame()) return;` |
| H4 | `game_sys_states.c:576` | The item branch becomes `else if (!Sr_Active() && (g_Controller0->clickedBtnFlags & ...item))`, because SR opens its status screen in H3. |
| H5 | `src/bodyprog/player_control.c:1618` (case `PlayerState_Idle`) and `:1663` (case None/Combat, first statement after the `#ifdef SH_PC_PORT`, ahead of the native gate ~:1679) | `if (Sr_Active()) { Sr_PlayerTick(player, extra); break; }` in both cases. |
| H6 | `player_control.c` `Player_Update` ~:889 (after the `func_8007C0D8`/`func_BC` block, inside the `g_DeltaTime` gate) | `if (Sr_Active()) Sr_PlayerPostUpdate(player, extra);`. Also skip `func_8007D090` (~:936), the PC aim torso tilt and the rear look (~:962-1004) when `Sr_Active()`. |
| H7 | `player_control.c:1582-1589` (healthSaturation regen) | Gate with `!Sr_Active()`. |
| H8 | `player_control.c:9975`, `:9980` (ledge fall state set in `func_8007C0D8`) | Skip the `Player_ExtraStateSet(...Fall*)` when `Sr_Active()`. Gravity still drops the body. |
| H9 | `player_control.c:10043` (immediately AFTER the `g_Player_DisableControl \|\| g_Player_DisableDamage` early-out block, so cutscene invulnerability is kept) | `if (Sr_Active() && Sr_ReceiveDamage(player, extra)) return;` |
| H10 | `game_sys_states.c:378` | `if (Sr_Active()) Sr_CombatUpdate(&g_SysWork.playerWork.player); else Player_CombatUpdate(...);` (the existing call goes in the else). |
| H11 | `src/bodyprog/gfx/world_draw.c:1589` and `:1698` inside `func_8003DA9C` | With `sr = Sr_Active() && charaId == Chara_Harry && boneCoords == g_SysWork.playerBoneCoords`: skip `WorldGfx_HeldItemDraw()` at :1589 when `sr`, and at :1698 call `SrJill_Draw(&g_OrderingTable0[g_ActiveBufferIdx], arg2)` instead of `func_80045534(...)` when `sr`. Keep the timer-fade lighting wrap and the `g_PsyX_NoShadowCast`/`g_PsyX_CharaFade` setup around it. This also covers the load-screen Harry draws. |
| H12 | `pc_port/src/pc_combat.c:601` `Pc_ExtraActionsUpdate`, `:674` `Pc_RearLookUpdate`; `pc_port/src/control_style.c:179` `Pc_ControlStyleUpdate`; `pc_crosshair.c` draw; `pc_playas.c` | Return early in the first two when `Sr_Active()`. In `Pc_ControlStyleUpdate`, force `ControlStyle_Classic` and ignore style changes. Hide the crosshair. Force PlayAs to Harry. |
| H13 | `src/bodyprog/events/events_util.c` ~:1139 (right after the `Pc_Rando_RemapItemTake` block in `Event_ItemTake`, using the remapped id/count/msg) | `if (Sr_Active() && Sr_ItemTake(itemId, itemCount, eventFlagIdx, mapMsgIdx)) return;` |
| H14 | `src/bodyprog/items/item_screens_3.c:4542` `Inventory_AddSpecialItem`, after the pickup-counter switch, before the append ~:4623 | `if (Sr_Active() && Sr_OnShItemAdded(itemId, itemCount)) return;` |
| H15 | `src/bodyprog/items/item_screens_2.c:1503` `Player_ItemRemove`, after the vanilla decrement when count > 0 | `if (Sr_Active()) Sr_OnShItemRemoved(itemId, count);` |
| H16 | `game_sys_states.c` `SysState_SaveMenu_Update` ~:1389, top of step 0 (~:1397) | `if (Sr_Active() && Sr_SavePointUpdate()) return;` |
| H17 | `src/bodyprog/game_boot/game_boot.c:48` (after `Game_SavegameResetPlayer`) | `if (Sr_Active()) Sr_NewGame();`. In the PC custom-map loadout (~:155-192), skip writing SH guns and ammo when `Sr_Active()`. |
| H18 | `game_sys_states.c` ~:1370 (`func_8003A16C` autosave); `src/screens/saveload/saveload.c` ~:2449 (save success), ~:2515 (load success), ~:2537 (continue); `src/bodyprog/events/title.c` ~:367 (Continue); `pc_port/src/pc_quicksave.c` save/load; `pc_port/src/pc_dark_harry.c:314` | Autosave and dark-harry: `Sr_OnAutosave()`. Save: `Sr_StateSave("mc%d_%d_%d")`. Load: `if (!Sr_StateLoad(key)) Sr_DeriveFromSh();`. Title Continue: `Sr_OnContinue()`. Quicksave: `Sr_StateSave/Load("qs%d")`. |
| H19 | `pc_port/src/dbg_overlay.c` `DbgOverlay_Render` (sibling list ~:2057, before `Pc_ConfirmDialog_Draw`) | `{ extern void SrUi_Draw(void); SrUi_Draw(); }` |
| H20 | `game_sys_states.c` `SysState_GameOver_Update` ~:1504, top | `if (Sr_Active() && Sr_GameOverUpdate()) return;` |
| H21 | `title.c:78` `GameState_MainMenu_Update`, top | `if (Sr_Active() && Sr_TitleUpdate()) return;`. When `g_SrTitleRequest` is nonzero, preselect Start or Load in the SH menu and clear it. |
| H22 | `src/bodyprog/sound/sd_call.c:476` `Sd_PlaySfx`, top | `if (Sr_Active() && SrAudio_ShSfxFilter(sfxId)) return NO_VALUE;` |
| H23 | `pc_port/src/pc_console_cmd.c` | Add an `sr` command that forwards the rest of the line to `Sr_ConsoleCmd`. |
| H24 | CMake | Nothing. `GLOB_RECURSE CONFIGURE_DEPENDS` picks up `pc_port/src/silentresident/*.c`, and `pc_port/src` is already an include dir, so `#include "silentresident/sr.h"` works. |

Hooks deliberately NOT added:
- The `g_Player_DisableControl` path (map overlay `func_B8`/`func_BC`). Scripts keep driving Harry and Jill mimics him (puppet).
- The MAP0_S00 scripted death. Control hands RE death there to SH's own `PlayerState_Death`, so the nightmare wake-up still runs.
- The SH map, options and pause menus.
- The flashlight toggle.
- The debug pause save combo.

As integrated:
- `Sr_Init` runs before `Pc_PlayAs_Init` (not after the plugins), so an active SR can refuse a play-as skin. Harry's skeleton must stay his own under Jill.
- Quick load (F8) opens the SH memcard screen, so the `saveload.c` load hook covers it. Quick save (F6) is refused while SR is active, because RE only saves at a typewriter for a ribbon. `SaveScreen_SaveGame` step 0 also refuses any write that no ribbon is owed for (`Sr_SaveAllowed`), except the dev pause-combo save and the Next Fear save.
- The footstep scope (audio request R1) brackets both `func_8007B924` calls in `player_control.c`.
- The custom-map New Game loadout keeps SH's own writes and then calls `Sr_DeriveFromSh`, which moves the guns, ammo and knife into the RE inventory.
- An attract demo also runs `Sr_NewGame`, because `GameBoot_SavegameInitialize` runs before `SysFlag_DemoActive` is set. This is harmless: New, Load and Continue each re-establish RE state. It cannot be gated on `ProcessFlag_BootDemo`, because the main menu sets that flag before a real New Game's savegame init too.

## 8. Module responsibilities

The files each module owns are listed in `modules.json`.

- **re1data**
  - File I/O under `re1_path` (case-insensitive).
  - Parsers for EMD, EMW, TMD, TIM, PIX, the icon sheet and IVM. All are 64-bit-safe little-endian reads with bounds checks; no file byte is ever cast to a pointer.
  - RGBA decode with any CLUT row.
  - Owns `g_SrJillEmd` and the weapon EMW cache.
- **jill**
  - Exact Joint_move, NewMotion and the bank selection (`g_SrJillAnim`).
  - Scaled draw meshes; joint 14 swaps to the weapon EMW mesh.
  - Skin decoded into pool slot 301 (two CLUT rows) and primitive clut rebasing.
  - The private `GsCOORDINATE2` rig of 1+15 coordinates (root from the player position plus RE yaw) and the per-joint view/world matrices.
  - A cloned transform/shade/emit lit chain (copied from `pc_wide_lm_draw.c`, with RE Q12 normals left unshifted), plus the fog veil quad.
  - `SrJill_JointWorldPos` for the muzzle.
- **control**
  - Core: config mirrors, `Sr_Init`/`Sr_Active`, the 30 Hz clock, the tick dispatch order (gameplay recon §1), freeze helpers, new-game fan-out and the console command.
  - The pad: raw word, remap, edges and latching.
  - Behaviours: idle, walk, turn, back-step and run, with exact tables.
  - The SH motion contract and the puppet mode.
  - The gun FSM 0x12–0x18: auto-target, follow, fire frames, the queued shot dispatched through `func_8008A0E4`, and reload.
  - RE HP: the damage intercept (SH difficulty scaling, then conversion to 96 HP), the hurt reaction, SH health mirroring, and death stages 0–2 handing off to SH GameOver (UI stage 3+).
- **items**
  - RE item tables: names, unknown names, descriptions, max quantities, heal values, combine recipes and icon rows.
  - The SH-to-RE map.
  - Inventory operations and the decomp's quirks.
  - Logic for the status screen, item box, prompts, CHECK/viewer, heal and ECG, and the station.
  - Pickup and award conversion (H13–H15).
  - USE on a key through `g_ItemTriggerItemIds`.
  - Ink ribbons.
  - The persistence sidecar and the autosave twin.
- **ui**
  - The GL overlay: its own program/VAO, nearest-filter texture cache, and 320x240 to 4:3 mapping.
  - The fontus glyph renderer and the ASCII-to-RE glyph encoder.
  - The message engine (UpdateMessageDisplay states).
  - Drawing the status screen, item box, ECG and heal sweep, prompts, fades, the station chooser and the typewriter.
  - The death display state machine and its draw, the RE title splash and its logic, and the item viewer (offscreen FBO, M3).
  - The `Sr_GameOverUpdate` and `Sr_TitleUpdate` hosts.
- **audio**
  - One SDL audio device with its own mixer: 16 SFX voices and BGM channels, with resampling, U8 and S16 input, and mono or stereo.
  - The SFX name table.
  - Volume following SH's SE/BGM options.
  - The `Sd_PlaySfx` filter table for Harry's sounds.
  - Optional BGM.

## 9. Per-frame data flow

SH may run at 30, 60 or an uncapped frame rate. RE logic runs only on 30 Hz ticks.

```
MainLoop frame
 ├─ input (g_Controller0) + PC post-processing
 ├─ H2  Sr_FrameBegin: SrPad_Latch (held + taps since last tick), acc += g_DeltaTime,
 │       g_SrTicksDue = acc / (4096/30) (0..4), g_SrPlayer.drove = 0
 └─ GameState_InGame_Update
     ├─ sysState update
     │   ├─ Gameplay: H3 Sr_GameplayFrame
     │   │     for each due tick: SrPad_Tick
     │   │        dead stage>=1 ........ death step (control)        [world keeps running in 1-2]
     │   │        menu/prompt/viewer ... SrItems_MenuTick + SrUi_MsgStep + SrUi_Tick
     │   │        status edge .......... SrItems_ToggleStatus (if not aiming)
     │   │        else ................. SrCtl_GameplayTick: behaviour + Joint_move
     │   │                               -> angle, speed (RE/tick), queued shot
     │   │     menu up -> SrCore_FreezeWorld, zero clicked/pulsed, return 1 (caller returns)
     │   │     aiming   -> clear the action bit so Event_Update doesn't fire pickups/doors
     │   ├─ EventCallback pickup: H13 Sr_ItemTake -> Sr_RunMenuFrame (prompt ticks)
     │   ├─ SaveMenu: H16 Sr_SavePointUpdate -> Sr_RunMenuFrame
     │   └─ GameOver: H20 Sr_GameOverUpdate -> death display/title ticks (ui)
     └─ world block (skipped while frozen)
         ├─ camera (SH road camera, M4: SR tripod after vcMoveAndSetCamera)
         ├─ Player_Update
         │   ├─ H9  Player_ReceiveDamage -> Sr_ReceiveDamage: hp -= scaled SH damage, hurtPending
         │   ├─ Player_LogicUpdate -> H5 Sr_PlayerTick (None/Combat/Idle):
         │   │       rotation.vy = Sr_ShYawFromRe(angle); g_Player_HeadingAngle = moveBack ? 0x800 : 0;
         │   │       D_800C4550 = Sr_ReToQ12(|speed|) * 30 (Q12/s, held between ticks); D_800C454C = 0;
         │   │       state None/Combat, upper/lower None, Harry hidden anim pinned idle; drove = 1
         │   ├─ func_8007C0D8: SH collision/slide/gravity/steps (H8 no fall states)
         │   └─ H6  Sr_PlayerPostUpdate: !drove -> puppet (Jill mimics Harry: angle from rotation,
         │           walk/idle anim from moveSpeed); keep g_SrPlayer.angle synced
         ├─ draw block: func_8003DA9C(Harry) -> H11 SrJill_Draw (pose = g_SrJillAnim, root = player pos + yaw)
         ├─ H10 Sr_CombatUpdate: dispatch queued shot via func_8008A0E4 (SH damage to npcs)
         └─ NPC update (enemies consume damage)
PsyX present -> post-capture -> H19 SrUi_Draw (status/box/messages/death/title, 320x240 native)
```

Notes:
- **Speeds.** Speed is per second and held between ticks, so the distance covered per second equals RE's per-tick distance x 30 at any frame rate.
- **Yaw.** Yaw changes in 30 Hz steps. Interpolating the drawn yaw is an M4 polish item (risk R6).
- **Event edges.** `SrPad.latchTap` keeps taps that happen between ticks. Taps are cleared only by `SrPad_Tick`, so no edge is lost at 144 fps.
- **Zero ticks.** When `g_DeltaTime == 0` (ReadMessage or SH pause), there are 0 ticks and Jill holds her pose.
- **Dropped ticks.** Ticks not consumed in a frame are dropped at the next `Sr_FrameBegin`.

## 10. Risks

| # | Risk | Mitigation |
|---|---|---|
| R1 | The RE-to-SH yaw relation (`a + 1024`) or handedness is wrong, so Jill moonwalks or holds the gun in her left hand. | One-frame visual test in M1, judged on a full-resolution crop. Only `Sr_ShYawFromRe` and the jill root matrix change. No axis remap is needed (formats §0.2). |
| R2 | Scale. The render recon assumed Jill is 1800 RE units tall; the formats recon measured 2793. | Use the measured value. One constant (`SR_RE_UNITS_PER_M`) plus `sr_scale_pct`, tuned against door frames. |
| R3 | Enemy grabs (attacks 49/54/56/66) expect Harry to enter grab states; refusing them can leave the enemy stuck. | Convert them to a plain hit (the `Pc_GrabGuard` fallback precedent). Watch Romper and Groaner, and log the attack id with `sr_debug`. |
| R4 | `func_8008A0E4` silently drops the shot unless the player's upper anim status is odd, and it installs Harry's anim-info tables. | `Sr_CombatUpdate` sets `extra.model.anim.status \|= 1` around the call and restores it. Log dropped shots. Shotgun pellets use SH's own pellet code with the SH shotgun `weaponAttack`. |
| R5 | High-FPS keyframe-equality bugs. | All frame-event tests happen inside RE ticks against Joint_move's frame counter, never per rendered frame. |
| R6 | 30 Hz yaw steps look steppy at 144 fps. | Acceptable for M1 (it is RE-authentic). Later, jill can interpolate the drawn root yaw between ticks. |
| R7 | Scripted cutscenes move Harry with SH anims Jill doesn't have. | Puppet mode: Jill mimics position and yaw with BODY 0 idle or W walk/run, chosen by `moveSpeed`. Cutscene-specific poses are out of scope. |
| R8 | Interactions while aiming. | The action press is swallowed for `Event_Update` while behaviour >= 0x12, so aiming doesn't pick up items or open doors. |
| R9 | Persistence divergence: an SR save loaded without SR, or a vanilla save loaded with SR. | The sidecar is keyed by memcard slot plus a fingerprint. `Sr_DeriveFromSh` is the fallback. Done: around the memcard write, `Sr_SaveWriteBack` puts the RE inventory and box into SH `items[]` (SH ids and counts, the equipped gun, boxed key items) and `Sr_SaveWriteBackUndo` restores the live SR-shaped `items[]`. On an SR load the box record wins over a written-back key item. |
| R10 | The audio device fails under WASAPI exclusive mode. | Log once and run silent. The upgrade path is the PsyCross host-mix hook (camera/audio recon D2). |
| R11 | Fog veil and per-character fog depth come from `func_80045534`, which SR skips. | jill replicates the bbox and calls `Gfx_FogOverlayQuadDraw` with Harry's `field_6` (render recon §12). |
| R12 | Freeze-frame capture: the SR UI must not be baked into the pause frame. | The UI draws post-capture, as the existing overlays do. |
| R13 | `ProcessFlag`/title/warm-boot paths reset RE state unexpectedly. | All resets go through `Sr_NewGame`, `Sr_StateLoad` and `Sr_OnContinue` only. |
| R14 | The audio filter mutes the wrong SH sfx ids. | Confirm every id with the existing `[SFX] Sd_PlaySfx` SH_DBG line before adding it to the table. |
| R15 | The decomp's 32-bit assumptions. | All RE parsing goes through `rd16`/`rd32` with offsets checked. SH pointer-versus-index rules apply when walking `g_SysWork.npcs`. |
| R16 | Module authors cannot link alone while other modules are missing. | Acceptance per module is `work/scripts/sr_check.sh` (a syntax and type check with the real flags). Optional standalone host tests go in the scratchpad. The integrator does the first full link. |

## 11. Integration and test plan

1. Run each module's `sr_check.sh` clean.
2. The integrator applies H0–H24, configures `pc_port/build` (Ninja, RelWithDebInfo, like the main clone) and builds with the documented command.
3. **Gate test.** With `silentresident=0`, the game behaves like pc-port: the intro alley, combat and pickups all run vanilla.
4. **M1 test.**
   - Use the cafe or the alley after the handgun is obtained. Console `sr give 2 15` and `sr give 11 30`.
   - Walk, run, turn and back-step, then aim and fire at an enemy.
   - Take damage and die.
   - The log must contain `[SR]` traces and no `[CLUTDROP]` for slot 301.
5. M2 and M3 tests follow the acceptance criteria in `modules.json`.

The user runs the game; agents never send global input.
