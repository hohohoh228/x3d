# x3d://cs2 — Cheat Console UI

High-fidelity, interactive mockup of the in-game **Cheat Console** for the Counter-Strike 2 cheat menu (`x3d`). The design applies the red-terminal / system-breach visual system and the card-based console layout to CS2 cheat modules (ESP / visuals / movement / combat / HUD / loadout / custom).

## Deliverables

| File | Purpose |
|---|---|
| `mockup-1280x720.png` | High-fidelity VISION tab mockup with `BOX_ESP` expanded (base resolution). |
| `mockup-1920x1080.png` | Same mockup scaled 1.5× for 1080p. |
| `style-guide.png` | Visual style guide (tokens, type, spacing, component states). |
| `index.html` | Interactive mockup (search, keyboard/controller navigation, presets, tooltips). |
| `style-guide.html` | Interactive visual style guide. |
| `styles.css`, `style-guide.css`, `app.js` | Mockup styles and behavior. |
| `assets/JetBrainsMono-Variable.ttf` | Embedded monospace typeface (SIL OFL). |

Open `index.html` or `style-guide.html` directly in a browser. The 1280×720 stage scales uniformly to any viewport.

## Style Guide (short version)

### Colour tokens

| Token | Hex | Role | Contrast |
|---|---|---|---|
| `--bg` | `#07040A` | App background / gaps | — |
| `--panel` | `#120809` | Bars, panels, cards (with 1px `--border`) | — |
| `--border` | `#3A0F12` | 1px borders / separators | non-text |
| `--red-primary` | `#FF2E3B` | Active states, section titles, primary accents | **5.54:1** on `--bg`, **5.36:1** on `--panel` |
| `--red-deep` | `#8C1520` | Inactive borders, fills, non-text accents | non-text |
| `--text-main` | `#FFD9DB` | Soft red-white body / labels | **15.72:1** on `--bg` |
| `--hint-text` | `#B08C90` | Hints, descriptions, metadata text | **6.79:1** on `--bg` |
| `--hint-decor` | `#7A4A4E` | Spec dim red-grey; decorative glyphs / empty blocks only | 2.83:1 — **not used for text** |
| `--amber` | `#FFB547` | Cooldowns and warnings only | **11.60:1** on `--bg` |

**Accessibility note:** the brief's hint token `#7A4A4E` falls below WCAG AA 4.5:1 on near-black, so hint *text* is lifted to `#B08C90` (6.79:1) while `#7A4A4E` is kept for non-text decoration. Inverted active-tab text uses `#07040A` on `#FF2E3B` = **5.54:1**.

### Typography

One family everywhere: **JetBrains Mono** (fallback Fira Code / DejaVu Sans Mono).

| Role | Size | Weight / spacing |
|---|---|---|
| Section titles (caps, `> ` prompt) | **18px** | 700, line-height 24px, letter-spacing 0.12em |
| Labels / card names (caps) | **14px** | 700, line-height 20px, letter-spacing 0.05em |
| Hints / descriptions / metadata | **11px** | 400–600, line-height 16px |

### Spacing scale

`4 / 8 / 12 / 16 / 24 px` — used for padding, stack gaps, card grid gutters (12px), main padding (16px) and section rhythm (24px).

### Terminal details & motion

- 4% CRT scanlines on surfaces (background layer, under text).
- Blinking 8×16px block cursor in `> search_`.
- `> ` prompt before section titles; no `//` prefixes and no dotted leader lines.
- Subtle red text glow only on active module titles and active toggles.
- Toggle snap **100ms**; inline `+` options expand **120ms** with `ClipRect` equivalent (`grid-template-rows`); panel-open glitch flicker **130ms**; section-title typewriter **24ms/char**.
- `prefers-reduced-motion` disables animations.

### Component states

| State | Text + shape cue | Colour / surface |
|---|---|---|
| **Default / Off** | `[OFF]`, hollow bracket toggle | `#8C1520` border, `#120809` card |
| **Hover** | Border snaps; 100ms snap | `#FF2E3B` border, subtle `rgba(255,46,59,.10)` wash |
| **Active / On** | `[ ON ]`, expanded card gets red border and red left bar | `#FF2E3B` title/toggle with soft glow, inset 2px red bar |
| **Disabled / Locked** | Dashed border, `[LOCKED]` amber tag, `[OFF]` disabled toggle, reason text (`disabled in this build`, `insufficient points`) | Muted card `#0C0608`; text stays `#B08C90` (6.6:1) |
| **Cooldown** | `[ COOLDOWN ]` amber tag, `[ ON ]` amber toggle, timer + progress bar; left bar amber | Amber `#FFB547` only (for timed modules / warnings) |

### Layout

- **Top bar (56px):** `x3d://cs2`, match status `ROUND 3 · 2–1 · 01:24`, status tags `TEAM T · 87 HP` and `CONNECTED · 180 FPS · 27ms`, `[X]`.
- **Left rail (188px):** numbered command tabs `[01] VISION` … `[06] CUSTOM`; active tab is inverted black-on-red with a separate 4px red bar at the left.
- **Main area:** `> search_` field with blinking cursor, `> VISION` section title, 2-column card grid. Each card: caps module name, one-line description, `COST` in points, `OVERHEAD` in ms, square `[ ON ] / [OFF]` toggle, and `+` inline options (COLOR swatches, RANGE slider, INTENSITY slider).
- **Right panel (236px):** `> PAYLOAD BUDGET` with block bar (`█████░░░ 5/8`), `ACTIVE MODULES` list for the local overlay, `profile_01…profile_05` save/load, input map.
- **Bottom bar (42px):** bracketed keycaps `[INSERT] menu [ESC] close [END] panic [↑↓] select [ENTER] toggle` + scrolling event log (`> BOX_ESP linked · > GLOW_TRACE linked · …`).

### VISION tab modules in the mockup

- `BOX_ESP` — active, expanded; options COLOR / RANGE / INTENSITY; 2 PT, 0.4ms.
- `GLOW_TRACE` — active; 1 PT, 0.2ms.
- `SKELETON` — off; 1 PT, 0.3ms.
- `HEALTH_BAR` — active; 1 PT, 0.1ms.
- `WEAPONS` — active; 1 PT, 0.1ms.
- `RADAR_HACK` — `[LOCKED] disabled in this build`; 2 PT, 0.6ms.
- Budget: `2 + 1 + 1 + 1 = 5/8` points. Locked/off modules do not count.

### Controls

- **Keyboard:** `↑/↓` select module · `Enter` toggle · `+/-` expand/collapse · `←/→` switch tab · `/` focus search · `1–5` load profile · `S` save profile · `L` load profile · `Insert` menu open/close · `Esc` close (or clear search first) · `End` panic hide · `F6` cycle focus · `Tab` normal focus traversal.
- **Controller:** D-pad select · A toggle · X options · LB/RB tabs · B close · Start menu.
- **Mouse:** click toggles, `+`, swatches, sliders, tabs, profiles; hover/focus shows a counterplay tooltip.
- **Profiles:** five loadout slots (`profile_01`…`profile_05`) persisted in page state; save/load updates the budget and card states.
