# Euphony

<div align="center">

**A fast, native YouTube Music & local audio desktop client written in [Blood](https://github.com/anomalyco/blood).**

[![Release](https://img.shields.io/badge/Release-v1.0.0%20Stable-2ea043?style=flat-square)](https://github.com/emira076/euphony/releases/latest)
[![Language](https://img.shields.io/badge/Language-Blood%20v0.0.25-c83e3b?style=flat-square)](https://github.com/anomalyco/blood)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20(D3D12)-0078d4?style=flat-square)](#build--run)
[![Audio](https://img.shields.io/badge/Audio-Win32%20waveOut%20%2B%20FFmpeg%20DSP-2ea043?style=flat-square)](#audio--dsp-engine)
[![Discord](https://img.shields.io/badge/Discord-Native%20IPC%20Rich%20Presence-5865F2?style=flat-square)](#discord-rich-presence)
[![License](https://img.shields.io/badge/License-MIT-amber?style=flat-square)](LICENSE)

*Borderless Direct3D 12 desktop chrome · ~7 MB standalone binary · True Shuffle · Word-by-word & semi-dynamic lyrics · Full YouTube Music library & Like/Dislike sync · Session auto-resume · Discord Rich Presence*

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
- **Direct3D 12 + DirectWrite UI** built on Blood's native `ui` package (`SUBSYSTEM:WINDOWS` ~7 MB standalone executable — zero Electron/WebView runtime, zero console window, ~15–25 MB resident RAM via Win32 working-set trimming).
- **Borderless Windows 11 Chrome** (`WM_NCCALCSIZE` + `DwmSetWindowAttribute` rounded corners, native drop shadow, edge resizing, Aero Snap, drag-to-move top bar, and integrated `—`, `□`, `×` controls).
- **Universal Right-Click Context Menu:** Right-click any **Song, Album, Playlist, Artist**, Now Playing cover, or player bar for quick actions, inline **Add to YouTube Music / Local Playlist**, **Go to artist**, **Go to album** (when the track belongs to a real album), and a frosted-glass **Track Details** modal — layered cleanly on top of Full-Screen Now Playing.
- **Hardware Navigation & Smooth Controls:** Full **Mouse 4 / Mouse 5** (`XBUTTON1` / `XBUTTON2`) back & forward navigation, real-time drag-scrubbing timeline with live hover timestamp tooltip (preserving paused state when seeking while paused), hover volume percentage badge, hover-underlined Artist & Album links, and keyboard shortcuts (`Ctrl+K` Search, `Ctrl+L` Lyrics, `Ctrl+Q` Queue, `Space` Play/Pause, `←/→` Seek, `Ctrl+←/→` Prev/Next, `Esc` Back).
- **7 Built-In Themes:** Maple Dark, Nord, Gruvbox, Rosé Pine, Solarized, Catppuccin Mocha, and Light — with adaptive frosted-mosaic ambient backdrops extracted from the playing album cover.

### YouTube Music, Full Pagination & Session Auto-Resume
- **Google / YouTube Music Sign-In & Live Sync:** One-click browser sign-in (`scripts/google_signin.py`) with pure-Blood SHA-1 `SAPISIDHASH` authentication and automatic background cookie rotation (`RotateCookies`), plus live **Thumbs Up / Thumbs Down** sync (`like/like`, `like/dislike`, `like/removelike`) directly with your YouTube Music **Liked Music** auto-playlist.
- **Full Library & Large Playlist Support:** Automatically follows YouTube Music continuation tokens across **all Library playlists, Albums, Artists, Subscriptions**, and streams **2,000+ song playlists (including Liked Music)** progressively with windowed 60 FPS rendering.
- **Session Cache & Auto-Resume:** Automatically remembers your last song, exact timestamp, full queue, shuffle/repeat mode, and active playlist/screen so relaunching picks up right where you left off (paused and stream-prewarmed for instant resume).
- **Instant Frame-1 Startup & `.t256` Artwork Engine:** Account, Pinned Playlists, and Home feeds hydrate directly from SQLite (`app_cache`) on launch while 4 parallel artwork workers read pre-decoded 1:1 `256×256` Lanczos-3 covers from disk (`< 0.2 ms`), backed by a canonical-key LRU GPU texture pool + `512×512` HD Now Playing slot.
- **Local Music Library:** Scan local folders (`MP3`, `FLAC`, `M4A`, `WAV`, `OGG`, `Opus`, `AAC`) with automatic sidecar `.ttml` / `.lrc` lyrics loading.

### Real-Time Word-by-Word & Semi-Dynamic Lyrics
- **6-Source Lyrics Cascade (with manual channel switcher):**
  1. Local sidecar `.ttml` / `.lrc`
  2. **BetterLyrics Unison** (`unison.betterlyrics.org` — exact YouTube `videoId` match)
  3. **Apple Music TTML** (`lrc.red` — word & line synced TTML)
  4. **LRCLIB 2026** (exact `/api/get`, strict `/api/search`, niche `q=` fallback, JSON/YAML word-sync `lyricsfile`, and instrumental detection)
  5. **BetterLyrics TTML** (`lyrics-api.boidu.dev` — duration-verified)
  6. **YouTube Music Official Lyrics** (plain full-text failsafe)
- **Word-Sync, Semi-Dynamic & Plain Modes:** Word-synced songs glide smoothly syllable-by-syllable (`33 ms` tick) centered on screen; line-synced tracks use crisp **semi-dynamic mode** (lighting the whole active line in pure white with zero guessed tempo drift); plain text, **Instrumental track**, and **No lyrics found** views handle every edge case cleanly with full UTF-8 support (accented, CJK, and emoji titles).
- **Interactive Lyrics:** Hover any synced line in white and click to seek, `♪ ♪ ♪` instrumental break markers, click Now Playing cover to pause/resume, and one-click `A/文` translation.

### Audio, True Shuffle & DSP Engine
- **Fast `VISIONOS` Stream Resolver + Native Win32 `waveOut` + FFmpeg PCM Engine** (`native/audio_win.c`) with 90-minute RAM stream caching (~85–250 ms playback start) and live 5-band audio metering.
- **True Shuffle (ON by Default, Toggleable):** Mathematically uniform **SplitMix64 Fisher-Yates** randomization across your **entire** playlist or queue (even 2,000+ Liked Music tracks) with zero YouTube Music algorithm bias, plus clean unshuffle restoration.
- **Streaming Quality & Gapless Playback:** High (`AAC up to 256 kbps`), Normal (`128 kbps`), or Low (`48 kbps`), with 15-second lookahead stream pre-resolution.
- **Equalizer & DSP:** 7 presets (`Flat`, `Bass Boost`, `Vocal`, `Rock`, `Electronic`, `Jazz`, `Acoustic`), **Bass** (`110 Hz`) & **Treble** (`6.5 kHz`) `±12 dB` shelf sliders with automatic anti-clipping headroom, configurable **Output Buffer Size** (`256–4096` frames), Skip Silence, Loudness Normalization (`dynaudnorm`, off by default), Tempo (`50%–200%`), Pitch Shift (`±12` semitones), and Sleep Timer.

### Discord Rich Presence
- Zero-dependency native Windows Discord IPC client (`\\.\pipe\discord-ipc-0..9` in `native/discord_win.c`) running on a non-blocking background thread.
- Fully customizable inside **Settings → Discord** with a **Live Profile Preview Card** and connection status badge:
  - Activity Type 2 (**"Listening to YouTube Music"** by default via App Name, switchable to Track Title or Artist Name)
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
This runs `blood check`, `blood test`, compiles `euphony.exe` with `--release --opt z --lto full` (~7 MB), and patches the executable to `SUBSYSTEM:WINDOWS` so it launches cleanly with no console window.

### Manual Commands
```powershell
blood check
blood test
blood build --release --opt z --lto full innertune.main -o euphony.exe
.\euphony.exe
```

---

## Acknowledgements
Inspired by [Venipa/maple](https://github.com/Venipa/maple) and [z-huang/InnerTune](https://github.com/z-huang/InnerTune), built natively from the ground up in [Blood](https://github.com/anomalyco/blood).

## License
Released under the [MIT License](LICENSE).
