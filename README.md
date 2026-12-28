# Euphony

<div align="center">

**A fast, native YouTube Music & local audio desktop client written in [Blood](https://github.com/anomalyco/blood).**

[![Language](https://img.shields.io/badge/Language-Blood%20v0.0.25-c83e3b?style=flat-square)](https://github.com/anomalyco/blood)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20(D3D12)-0078d4?style=flat-square)](#build--run)
[![Audio](https://img.shields.io/badge/Audio-Win32%20waveOut%20%2B%20FFmpeg%20DSP-2ea043?style=flat-square)](#audio--dsp-engine)
[![Discord](https://img.shields.io/badge/Discord-Native%20IPC%20Rich%20Presence-5865F2?style=flat-square)](#discord-rich-presence)
[![License](https://img.shields.io/badge/License-MIT-amber?style=flat-square)](LICENSE)

*Borderless Direct3D 12 desktop chrome · Real-time word-by-word syllable-ramping lyrics · Built-in Equalizer & Gapless Playback · Customizable Discord Rich Presence*

</div>

---

## Preview

| Home & Docked Queue | Ambient Now Playing (Word-Sync Lyrics) |
| :---: | :---: |
| ![Euphony Home](docs/screenshots/home.png) | ![Euphony Word-Sync Lyrics](docs/screenshots/lyrics.png) |

| Customizable Discord Rich Presence | Playback, Quality & Audio DSP Settings |
| :---: | :---: |
| ![Euphony Discord Settings](docs/screenshots/discord.png) | ![Euphony Playback Settings](docs/screenshots/settings.png) |

---

## Highlights

### Native Frameless Desktop Experience
- **Direct3D 12 + DirectWrite UI** built on Blood's native `ui` package (`SUBSYSTEM:WINDOWS` standalone executable — zero Electron/WebView runtime, zero console window).
- **Borderless Windows 11 Chrome** (`WM_NCCALCSIZE` + `DwmSetWindowAttribute` rounded corners, native drop shadow, edge resizing, Aero Snap, drag-to-move top bar, and integrated `—`, `□`, `×` controls).
- **Hardware Navigation:** Full **Mouse 4 / Mouse 5** (`XBUTTON1` / `XBUTTON2` & `APPCOMMAND_BROWSER_BACKWARD/FORWARD`) back & forward navigation, plus keyboard shortcuts (`Ctrl+K` Search, `Ctrl+L` Lyrics, `Ctrl+Q` Queue, `Space` Play/Pause, `←/→` Seek, `Ctrl+←/→` Prev/Next, `Esc` Back).
- **7 Built-In Themes:** Maple Dark, Nord, Gruvbox, Rosé Pine, Solarized, Catppuccin Mocha, and Light — with adaptive ambient accents extracted from the playing album cover.

### YouTube Music & Instant Local Caching
- **Google / YouTube Music Sign-In:** One-click browser sign-in (`scripts/google_signin.py`) with pure-Blood SHA-1 `SAPISIDHASH` authentication, syncing your personalized Home feed, Playlists, Liked Songs, Albums, Artists, Subscriptions, and History.
- **Instant Frame-1 Startup:** Account, Pinned Playlists, and Home feeds hydrate directly from SQLite (`app_cache`) on launch while refreshing live data in the background.
- **Parallel `.t224` Artwork Engine:** 4 concurrent artwork workers read pre-decoded `224×224` square-cropped thumbnails straight from disk (`< 0.2 ms` per cover), backed by a hard-capped 84-slot LRU GPU texture pool (`replace_image`) plus a dedicated `640×640` HD slot for the Now Playing cover.
- **Local Music Library:** Scan local folders (`MP3`, `FLAC`, `M4A`, `WAV`, `OGG`, `Opus`, `AAC`) with automatic sidecar `.ttml` / `.lrc` lyrics loading.

### Real-Time Word-by-Word Syllable Lyrics
- **6-Source Lyrics Cascade:**
  1. Local sidecar `.ttml` / `.lrc`
  2. **Apple Music TTML** (`lyrics-api.binimum.org` — word-by-word)
  3. **BetterLyrics TTML** (`api.betterlyrics.org` — word-by-word)
  4. **LRCLIB 2026** (`lyricsfile` word-sync YAML + `syncedLyrics` LRC)
  5. **BetterLyrics Unison** (`unison.betterlyrics.org`)
  6. **YouTube Music Official Lyrics**
- **Flicker-Free Syllable Light-Sweep:** Stable per-character nodes smoothly ramp opacity (`0.34 → 1.00`) across each enunciated syllable at 30 fps (`33 ms` tick), with click-to-seek, `♪ ♪ ♪` instrumental break markers, and one-click `A/文` translation.
- **Click Cover to Pause/Resume:** Clicking the Now Playing cover toggles playback with a subtle pause overlay.

### Audio & DSP Engine
- Native **Win32 `waveOut` + hidden FFmpeg PCM streaming** (`native/audio_win.c`) with live 5-band audio metering.
- **Streaming Quality:** High (`AAC up to 256 kbps`), Normal (`128 kbps`), or Low (`48 kbps`).
- **Gapless Playback:** Pre-resolves the next track's stream URL 15 seconds before the current track finishes.
- **Equalizer & DSP:** 7 presets (`Flat`, `Bass Boost`, `Vocal`, `Rock`, `Electronic`, `Jazz`, `Acoustic`), **Bass** (`110 Hz`) & **Treble** (`6.5 kHz`) `±12 dB` shelf sliders with automatic anti-clipping headroom, configurable **Output Buffer Size** (`256–4096` frames), Skip Silence, Loudness Normalization (`dynaudnorm`), Tempo (`50%–200%`), Pitch Shift (`±12` semitones), and Sleep Timer.

### Discord Rich Presence
- Zero-dependency native Windows Discord IPC client (`\\.\pipe\discord-ipc-0..9` in `native/discord_win.c`) running on a non-blocking background thread.
- Fully customizable inside **Settings → Discord** with a **Live Profile Preview Card** and connection status badge:
  - Activity Type 2 (**"Listening to"**) with selectable status header (`Track Title`, `Artist Name`, or `App Name`)
  - Custom `{title}`, `{artist}`, `{album}`, `{source}` templates for **Details**, **State**, and **Cover Art Tooltip**
  - Custom action button label, custom Discord Client ID override, and toggles for album art, live timestamps, YouTube Music link button, and paused visibility.

---

## Architecture

| File | Responsibility |
| :--- | :--- |
| [`main.blood`](main.blood) | Application entry point, event loop, instant SQLite boot path, 84-slot LRU GPU texture pool, Mouse 4/5 polling |
| [`ui_components.blood`](ui_components.blood) | Frameless top bar & window controls, sidebar, queue panel, bottom player bar, isolated Ambient Now Playing & lyrics renderer |
| [`ui_screens.blood`](ui_screens.blood) | Home, Explore, Library, On This Computer, History, Search, Album/Artist/Playlist detail views, and tabbed Settings UI |
| [`innertube.blood`](innertube.blood) | Pure-Blood HTTPS/TLS 1.3 YouTube Music InnerTube API client, radio queue, stream resolver, offline downloader |
| [`auth.blood`](auth.blood) | Pure-Blood SHA-1 (`SAPISIDHASH`) signer & browser login bridge (`scripts/google_signin.py`) |
| [`lyrics.blood`](lyrics.blood) | 6-source TTML/YAML/LRC parser, word timing normalizer, zero-flicker syllable-ramp engine, translation |
| [`artwork.blood`](artwork.blood) | HD CDN URL upgrader, square center-cropper, `.t224` binary cache, 3-pass Gaussian frosted mosaic backdrop generator |
| [`db.blood`](db.blood) | Pure-Blood SQLite 3 persistence (`songs`, `playlists`, `play_history`, `settings`, `app_cache`) |
| [`discord.blood`](discord.blood) & [`native/discord_win.c`](native/discord_win.c) | Native Windows Discord IPC named-pipe Rich Presence & template engine |
| [`audio.blood`](audio.blood) & [`native/audio_win.c`](native/audio_win.c) | Native Win32 `waveOut` + FFmpeg PCM audio streaming, EQ, DSP, and 5-band spectrum |
| [`window_win.blood`](window_win.blood) & [`native/window_win.c`](native/window_win.c) | Native Windows 10/11 frameless `WM_NCCALCSIZE` chrome, DWM rounded corners, drag-to-move, Mouse 4/5 navigation |
| [`worker.blood`](worker.blood) | Dedicated API/audio worker + 4 parallel artwork workers |
| [`theme.blood`](theme.blood) & [`icons.blood`](icons.blood) | 7 Maple-inspired palettes + custom vector canvas icon set |

---

## Build & Run

### Prerequisites (Windows 10/11 x64)
- **[Blood](https://github.com/anomalyco/blood)** toolchain (`v0.0.25+`)
- **LLVM / Clang** (`clang.exe`, `lld-link.exe`) + Windows SDK / Visual Studio Build Tools (`editbin.exe` for `SUBSYSTEM:WINDOWS`)
- **`ffmpeg.exe`** on `PATH` (audio decoding & DSP)
- Optional: **`yt-dlp`** on `PATH` (stream fallback) and **Python 3 + Microsoft Edge** (one-click Google Sign-In)

### One-Command Standalone Release Build
```powershell
.\build.ps1
```
This runs `blood check`, `blood test`, compiles `euphony.exe` with `--release --opt 3 --lto thin`, and patches the executable to `SUBSYSTEM:WINDOWS` so it launches cleanly with no console window.

### Manual Commands
```powershell
blood check
blood test
blood build --release --opt 3 --lto thin innertune.main -o euphony.exe
.\euphony.exe
```

---

## Acknowledgements
Inspired by [Venipa/maple](https://github.com/Venipa/maple) and [z-huang/InnerTune](https://github.com/z-huang/InnerTune), built natively from the ground up in [Blood](https://github.com/anomalyco/blood).

## License
Released under the [MIT License](LICENSE).
