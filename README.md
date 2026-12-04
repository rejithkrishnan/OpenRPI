<p align="center">
  <img src="sce_sys/icon0.png" width="128" alt="OpenRPI app icon">
</p>

# OpenRPI

[![Build](https://github.com/rejithkrishnan/OpenRPI/actions/workflows/build.yml/badge.svg)](https://github.com/rejithkrishnan/OpenRPI/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/rejithkrishnan/OpenRPI?label=release)](https://github.com/rejithkrishnan/OpenRPI/releases)
[![Platform](https://img.shields.io/badge/platform-PS4-003791)](https://github.com/rejithkrishnan/OpenRPI)
[![License](https://img.shields.io/github/license/rejithkrishnan/OpenRPI)](LICENSE)

**OpenRPI** installs PKG files on a jailbroken PS4 over your home network.
Send an install from a PC, a phone, or any script, and monitor or control
every transfer on a couch-friendly 1080p TV dashboard. No USB drives, no
copying files back and forth.

OpenRPI builds on [AldySan's Remote PKG Installer NextGen](https://github.com/AldySan/ps4_remote_pkg_installer_nextgen)
and flatz's original [ps4_remote_pkg_installer](https://github.com/flatz/ps4_remote_pkg_installer),
compiled with the [OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain),
keeping the legacy API intact while delivering a redesigned PS4 UI and
stability/performance improvements.

## Highlights

- **Embedded Web UI (`http://<PS4-IP>:12800/`)**: Open the PS4 URL in any
  browser on your network for a responsive dashboard with live console/storage
  status, total download bandwidth, direct single or multi-line split PKG URL
  and `ref_pkg_url` install forms, auto-refreshing transfer cards (progress,
  avg/peak speed, elapsed time, ETA, preparing/copying phases, piece progress,
  required FW, error hints), Pause/Resume/2-step Stop, Clear Finished, and an
  Activity Log viewer. API/curl clients without `Accept: text/html` continue to
  receive JSON on `/`.
- **3-tab PS4 dashboard (`L1` / `R1`)**:
  - **TRANSFERS**: Roomy transfer cards (`112x112` icons, status pills, solid
    progress bars, BGFT phase status, multi-part piece progress, remaining
    bytes, required FW, source host, live total `DL` bandwidth, `FREE / TOTAL`
    storage strip, `R2` queue filter `ALL`/`ACTIVE`/`FINISHED`), contextual PS4
    button hints, action toasts, and an onboarding screen showing the console's
    live Web UI / API URL.
  - **ACTIVITY LOG**: Full-height scrollable log viewer (`D-Pad Up/Down`)
    with color-coded `ERROR`, `WARN`, and `INFO` entries.
  - **INFO & GUIDE**: Live network/port status, visual storage usage bar with
    queued-space warning, queue breakdown, ready-to-use Web UI and API URLs,
    and a controller guide.
- **Full PKG details (`Triangle`)**: Expand any transfer card to inspect its
  version, required firmware (`SYSTEM_VER`), Title ID, Content ID, friendly
  type (`Game`, `DLC`, `Patch`, `App`), transferred/remaining bytes, current/avg/peak
  speed, active elapsed time, ETA, piece progress, source host/URL, and
  human-readable error hints (including `0x80990015`, `0x80990004`, and
  `0x80431064`).
- **User-friendly controller input**: Directional hold-to-repeat (380 ms delay,
  85 ms interval on D-pad and left stick; action/shoulder buttons stay
  single-press), 2-step `O` stop confirmation (press twice within 3 seconds),
  `L2` to clear finished jobs, and `R2` to cycle queue filters.
- **Fast & stable internals**:
  - Accurate PS4 `/data` free & total storage reporting via `statfs` (fixing an
    OpenOrbis `libc` `statvfs` uninitialized-struct bug).
  - HTTP keep-alive session reuse and zero-copy reads during PKG preparation,
    eliminating redundant TCP/TLS handshakes and probes.
  - Non-blocking task polling (BGFT IPC runs outside the task registry lock),
    cached IP lookups, generation-gated UI snapshots, and batched HTTP JSON
    responses.
- **Works with or without a network**: Never crashes or exits when offline;
  the HTTP server starts automatically once a network link is available.
- **Legacy + v2 APIs**: 100% compatible with existing RPI tools/scripts plus a
  RESTful v2 API for jobs, storage, and logs.

## Requirements

- A PS4 with HEN / GoldHEN active (or any kernel payload that provides fPKG
  support and a `/data` mount)
- A device on the same network to send installs from (PC, phone, or script)

## Installation

### Option 1: download a release

Go to the [releases page](https://github.com/rejithkrishnan/OpenRPI/releases)
and grab the latest `OpenRPI-x.y.z.pkg`. Every release ships with a
ready-to-install package built by CI.

### Option 2: build from source

You will need the
[OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain)
(set the `OO_PS4_TOOLCHAIN` environment variable), `clang`, `lld`, `python3`,
and `bucanero/SDL-PS4` (`libSDL2.a`):

```sh
export OO_PS4_TOOLCHAIN=/path/to/OpenOrbis/PS4Toolchain
make
```

The final package is `IV0000-ORPI00001_00-OPENRPI000000000.pkg` (`Title ID: ORPI00001`).

Install the resulting `.pkg` on your PS4 using GoldHEN Package Installer (or
push it over the network via an existing RPI instance), and launch **OpenRPI**
from the home screen.

## Usage

1. Launch **OpenRPI**. The dashboard shows the console's IP address, port,
   free storage, and transfer queue.
2. From any browser on the same network, open `http://<PS4-IP>:12800/` for the
   built-in Web UI (or send PKG URLs via HTTP from any tool/script).
3. Monitor and control transfers with the DualShock 4 controller:

| Button | Action |
|---|---|
| D-pad Up / Down (or L-Stick) | Select transfer or scroll Activity Log (hold to repeat) |
| L1 / R1 (or D-pad Left / Right) | Switch tabs (Transfers, Activity Log, Info & Guide) |
| L2 | Clear finished jobs (completed, already installed, failed, stopped) |
| R2 | Cycle transfer filter (`ALL` / `ACTIVE` / `FINISHED`) |
| X (Cross) | Pause / resume the selected transfer |
| O (Circle) | Stop the selected transfer (press twice within 3s to confirm) |
| [ ] (Square) | Re-transfer a completed, failed, or stopped job |
| ▲ (Triangle) | Expand / hide full PKG details |
| OPTIONS | Exit |

Transfers run through the system's BGFT download manager, so they continue in
the background even after you close OpenRPI.

### Quick start (from a PC)

```sh
# Check the server
curl http://<PS4-IP>:12800/api/v2/system

# Install a package (URL served by any Range-capable HTTP server on your network)
curl -v 'http://<PS4-IP>:12800/api/install' \
  --data '{"type":"direct","packages":["http://<PC-IP>:8080/UP0001-CUSA09311_00-GAME.pkg"]}'

# Watch progress (speed, percent, ETA)
curl 'http://<PS4-IP>:12800/api/v2/jobs'

# Pause / resume / stop / clear jobs
curl 'http://<PS4-IP>:12800/api/v2/jobs/1/pause' -X POST
curl 'http://<PS4-IP>:12800/api/v2/jobs/1/resume' -X POST
curl 'http://<PS4-IP>:12800/api/v2/jobs/1/stop' -X POST
curl 'http://<PS4-IP>:12800/api/v2/jobs/clear' -X POST
```

The full API reference (legacy and v2) lives in [docs/API.md](docs/API.md).

### Changing the port

The server listens on port **12800** by default. To use a different one,
change `APP_DEFAULT_PORT` in [src/version.h](src/version.h) and rebuild.

## Development

Host unit tests cover the portable core (util, SFO, and pkg parsing) and
run on your machine, no PS4 needed:

```sh
make test
```

Fixtures in `tests/data/` are generated from a real build: `param.sfo`
and the first 0x3000 bytes of a real package header.

The dashboard renders with a generated bitmap font and generated splash
assets. Regenerate them with:

```sh
python3 tools/gen_font.py    # embedded font (requires Pillow)
python3 tools/gen_assets.py  # icon and splash screens (requires Pillow)
```

Project layout:

```
src/               application code (C11, no framework)
thirdparty/        vendored cJSON + dbglogger (MIT), custom libSceBgft stub
tools/             asset/font generators, host unit tests
tests/data/        unit test fixtures
docs/API.md        HTTP API reference (legacy + v2)
DESIGN.md          design direction and palette for the dashboard
```

Every pull request into `dev` and every push to `main` is built by CI,
and each release pkg is attached to its GitHub release automatically.

## Technology

- Plain C11 and one Makefile, no framework
- SDL2 (OpenOrbis Piglet GPU port) for the dashboard
- [cJSON](https://github.com/DaveGamble/cJSON) and
  [dbglogger](https://github.com/bucanero/dbglogger) as vendored libraries
- Python with Pillow for the font and asset generators
- GitHub Actions for CI and releases

## Contributing

Issues and pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md) and
our [Code of Conduct](CODE_OF_CONDUCT.md).

## Credits

- AldySan: [ps4_remote_pkg_installer_nextgen](https://github.com/AldySan/ps4_remote_pkg_installer_nextgen)
- flatz: the original [Remote Package Installer](https://github.com/flatz/ps4_remote_pkg_installer)
- OpenOrbis Team: the OpenOrbis PS4 Toolchain and SDL2 port
- DaveGamble: [cJSON](https://github.com/DaveGamble/cJSON) (MIT)
- bucanero: [dbglogger](https://github.com/bucanero/dbglogger) (MIT)

## License

GPL-3.0, see [LICENSE](LICENSE).
