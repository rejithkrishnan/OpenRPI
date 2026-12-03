# Design

Design direction for the OpenRPI on-screen dashboard, recorded so every future
change starts from the same place. The dashboard is the only UI in the repo:
the HTTP server exposes the API and static manifest/icon serving.

## Direction

Modern minimalist, clean, professional. Brand soul: comfort and ease.
The screen is read from a couch: calm surfaces, a uniform job list, no
motion. Dials: ENERGY 1 / RHYTHM 1 / MOTION 1.

## Layout

3-tab structure switchable via `L1`/`R1` (or `D-pad Left`/`Right`), keeping
each view uncluttered at 1920x1080:

- **Header (`88px`)**: Top-left flight recorder HUD (`diag_hud`), `OPENRPI`
  wordmark + version, and right-aligned tab pills (`TRANSFERS`,
  `ACTIVITY LOG`, `INFO & GUIDE`).
- **Status Strip (`58px`)**: Connection indicator + live `IP:port`, cached
  free storage (`/data`), active job count, and total jobs.
- **Main Content**:
  - `TRANSFERS`: Roomy `176px` transfer cards (`112x112` icon box, state pill,
    solid progress bar, inline contextual hint/error, and full-size percent,
    speed, and ETA), expandable `216px` details panel (`Triangle`), and a
    centered onboarding card when empty showing the console's real URL.
  - `ACTIVITY LOG`: Full-height 20-line scrollable log viewer (`D-pad Up`/`Down`)
    with color-coded `ERROR`, `WARN`, and `INFO` lines.
  - `INFO & GUIDE`: Side-by-side System & Network summary (with live API
    endpoints) and visual DualShock 4 Controller Guide.
- **Toast & Footer (`64px`)**: Temporary action feedback banner above the
  footer, and contextual color-coded PS4 button pills (`X`, `O`, `[ ]`, `TRI`,
  `L1/R1`, `OPT`) showing only actions valid for the selected job.

## Typeface

Monospace bitmap font: DejaVu Sans Mono at size 15, rendered into 12x21
px cells by `tools/gen_font.py`. Reason: the fixed-cell bitmap renderer
keeps the UI layer simple and predictable on console hardware, and the
audience is technical. Comfort is delivered by size and spacing, not by
the face: titles, status figures, percent, speed, and eta render at full size
(24x42 px cells), while secondary metadata, pills, and logs stay at the
small scale (12x21 px).

## Palette

Own neutrals on a PS4-adjacent blue-black, one teal accent, and three
status hues. Values live in `src/ui.c`; every text/surface pair used by
the dashboard passes WCAG AA (computed, worst pair 4.69:1).

| Token        | Value     | Role                            |
|--------------|-----------|---------------------------------|
| `COL_BG`     | `#0B1220` | canvas, darkest surface         |
| `COL_PANEL`  | `#111A2C` | card surface                    |
| `COL_PANEL2` | `#16233A` | status strip, selected card     |
| `COL_TRACK`  | `#1B2C46` | progress bar groove             |
| `COL_BORDER` | `#2E4160` | quiet blue boundary             |
| `TXT_TEXT`   | `#EAF0F8` | soft cool white, primary text   |
| `TXT_DIM`    | `#9AACC4` | blue-tinted gray, secondary     |
| `TXT_ACCENT` | `#39D2C0` | teal, clear of the status hues  |
| `TXT_GREEN`  | `#3FB950` | completed                       |
| `TXT_RED`    | `#F85149` | failed                          |
| `TXT_YELLOW` | `#D29922` | paused / waiting                |

Button badge border accents (`COL_BTN_*`) frame `COL_PANEL2` pills with
`TXT_TEXT` labels: Cross `#4C9AFF`, Circle `#F85149`, Square `#E86EB5`,
Triangle `#3FB950`, Neutral `#9AACC4`.

Contrast (WCAG 2.x, computed): all 14 text/surface pairs the dashboard
uses pass AA (>= 4.5:1). Worst: `TXT_RED` on `COL_PANEL2` at 4.69:1.
Strongest: `TXT_TEXT` on `COL_BG` at 16.33:1.

## Rules of thumb for changes

- Keep surfaces calm and the structure driven by content: header/tabs,
  status strip, active tab panel, footer.
- Every figure on screen must be real data with an honest `n/a` fallback.
- Text/surface pairs must pass WCAG AA before shipping; recompute when
  touching either side.
- No em dashes in product text; plain punctuation only.
