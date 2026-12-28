// Native Windows Win32 waveOut + FFmpeg PCM audio streaming engine for InnerTune-Blood.
// Supports instant pause/resume, exact seeking, real-time volume scaling, tempo/pitch shift,
// audio normalization (dynaudnorm), skip silence (silenceremove), and 5-band live audio metering.

#include <windows.h>
#include <mmsystem.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define IT_SAMPLE_RATE 48000
#define IT_CHANNELS    2
#define IT_BITS        16
#define IT_NUM_BUFS    6
#define IT_BUF_BYTES   16384

// Playback state enum matching Blood AudioState
#define IT_STATE_STOPPED   0
#define IT_STATE_BUFFERING 1
#define IT_STATE_PLAYING   2
#define IT_STATE_PAUSED    3
#define IT_STATE_ENDED     4
#define IT_STATE_ERROR     5

typedef struct {
    CRITICAL_SECTION lock;
    CRITICAL_SECTION op_lock;
    bool initialized;
    volatile LONG state;
    volatile LONG stop_req;
    volatile LONG paused;
    volatile LONG volume_milli;     // 0..1000
    volatile LONG64 seek_ms;
    volatile LONG64 played_bytes;
    volatile LONG band_milli[5];    // 0..1000 normalized RMS energy per pseudo-band
    volatile LONG generation;
    volatile LONG chunk_bytes;      // active waveOut buffer size (1024..16384 bytes)

    HANDLE worker_thread;
    HANDLE child_proc;
    HANDLE pipe_read;
    HWAVEOUT hwo;
    HANDLE buf_event;
    WAVEHDR headers[IT_NUM_BUFS];
    uint8_t buffers[IT_NUM_BUFS][IT_BUF_BYTES];

    // Pending command params copied for thread
    wchar_t cmd_line[8192];
} AudioEngine;

static AudioEngine g_audio;

static void CALLBACK wave_out_proc(HWAVEOUT hwo, UINT msg, DWORD_PTR inst, DWORD_PTR p1, DWORD_PTR p2) {
    (void)hwo; (void)inst; (void)p1; (void)p2;
    if (msg == WOM_DONE && g_audio.buf_event) {
        SetEvent(g_audio.buf_event);
    }
}

static void reset_bands(void) {
    for (int i = 0; i < 5; i++) {
        InterlockedExchange(&g_audio.band_milli[i], 0);
    }
}

static void update_bands_from_pcm(const int16_t *samples, size_t frames) {
    if (frames < 16) return;
    // Fast 5-band envelope estimator using simple difference/smoothing filters (zero FFT overhead).
    double e[5] = {0, 0, 0, 0, 0};
    double lp1 = 0.0, lp2 = 0.0, lp3 = 0.0, prev = 0.0;
    size_t step = frames > 1024 ? frames / 1024 : 1;
    size_t count = 0;
    for (size_t i = 0; i < frames; i += step) {
        double mono = ((double)samples[i * 2] + (double)samples[i * 2 + 1]) * (0.5 / 32768.0);
        lp1 += 0.03 * (mono - lp1);
        lp2 += 0.12 * (mono - lp2);
        lp3 += 0.35 * (mono - lp3);
        double sub = lp1;
        double bass = lp2 - lp1;
        double mid = lp3 - lp2;
        double high = mono - lp3;
        double air = mono - prev;
        prev = mono;
        e[0] += sub * sub;
        e[1] += bass * bass;
        e[2] += mid * mid;
        e[3] += high * high;
        e[4] += air * air;
        count++;
    }
    if (count == 0) return;
    static const double gains[5] = { 3.2, 4.2, 5.2, 6.2, 4.8 };
    for (int b = 0; b < 5; b++) {
        double rms = sqrt(e[b] / (double)count) * gains[b];
        if (rms > 1.0) rms = 1.0;
        LONG target = (LONG)(rms * 1000.0);
        LONG cur = InterlockedCompareExchange(&g_audio.band_milli[b], 0, 0);
        LONG smoothed = (cur * 6 + target * 4) / 10;
        InterlockedExchange(&g_audio.band_milli[b], smoothed);
    }
}

static void terminate_child_locked(void) {
    if (g_audio.pipe_read) {
        CloseHandle(g_audio.pipe_read);
        g_audio.pipe_read = NULL;
    }
    if (g_audio.child_proc) {
        TerminateProcess(g_audio.child_proc, 0);
        WaitForSingleObject(g_audio.child_proc, 300);
        CloseHandle(g_audio.child_proc);
        g_audio.child_proc = NULL;
    }
}

static void close_waveout_locked(void) {
    if (g_audio.hwo) {
        waveOutReset(g_audio.hwo);
        for (int i = 0; i < IT_NUM_BUFS; i++) {
            if (g_audio.headers[i].dwFlags & WHDR_PREPARED) {
                waveOutUnprepareHeader(g_audio.hwo, &g_audio.headers[i], sizeof(WAVEHDR));
            }
        }
        waveOutClose(g_audio.hwo);
        g_audio.hwo = NULL;
    }
    if (g_audio.buf_event) {
        CloseHandle(g_audio.buf_event);
        g_audio.buf_event = NULL;
    }
}

static DWORD WINAPI audio_worker_proc(LPVOID arg) {
    LONG my_gen = (LONG)(intptr_t)arg;

    // 1. Open waveOut device
    WAVEFORMATEX wfx;
    ZeroMemory(&wfx, sizeof(wfx));
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = IT_CHANNELS;
    wfx.nSamplesPerSec = IT_SAMPLE_RATE;
    wfx.wBitsPerSample = IT_BITS;
    wfx.nBlockAlign = (IT_CHANNELS * IT_BITS) / 8;
    wfx.nAvgBytesPerSec = IT_SAMPLE_RATE * wfx.nBlockAlign;

    HANDLE ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    HWAVEOUT hwo = NULL;
    MMRESULT mr = waveOutOpen(&hwo, WAVE_MAPPER, &wfx, (DWORD_PTR)wave_out_proc, 0, CALLBACK_FUNCTION);
    if (mr != MMSYSERR_NOERROR || !hwo) {
        if (ev) CloseHandle(ev);
        if (InterlockedCompareExchange(&g_audio.generation, 0, 0) == my_gen) {
            InterlockedExchange(&g_audio.state, IT_STATE_ERROR);
        }
        return 1;
    }

    // 2. Create stdout pipe & spawn ffmpeg hidden
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE pipe_r = NULL, pipe_w = NULL;
    if (!CreatePipe(&pipe_r, &pipe_w, &sa, IT_BUF_BYTES * 8)) {
        waveOutClose(hwo);
        if (ev) CloseHandle(ev);
        InterlockedExchange(&g_audio.state, IT_STATE_ERROR);
        return 1;
    }
    SetHandleInformation(pipe_r, HANDLE_FLAG_INHERIT, 0);

    HANDLE nul_h = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul_h ? nul_h : INVALID_HANDLE_VALUE;
    si.hStdOutput = pipe_w;
    si.hStdError = nul_h ? nul_h : INVALID_HANDLE_VALUE;

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    wchar_t cmd_copy[8192];
    EnterCriticalSection(&g_audio.lock);
    wcsncpy(cmd_copy, g_audio.cmd_line, 8191);
    cmd_copy[8191] = 0;
    LeaveCriticalSection(&g_audio.lock);

    BOOL ok = CreateProcessW(NULL, cmd_copy, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(pipe_w);
    if (nul_h && nul_h != INVALID_HANDLE_VALUE) CloseHandle(nul_h);

    if (!ok) {
        CloseHandle(pipe_r);
        waveOutClose(hwo);
        if (ev) CloseHandle(ev);
        InterlockedExchange(&g_audio.state, IT_STATE_ERROR);
        return 1;
    }
    CloseHandle(pi.hThread);

    EnterCriticalSection(&g_audio.lock);
    g_audio.hwo = hwo;
    g_audio.buf_event = ev;
    g_audio.child_proc = pi.hProcess;
    g_audio.pipe_read = pipe_r;
    for (int i = 0; i < IT_NUM_BUFS; i++) {
        ZeroMemory(&g_audio.headers[i], sizeof(WAVEHDR));
        g_audio.headers[i].lpData = (LPSTR)g_audio.buffers[i];
        g_audio.headers[i].dwBufferLength = IT_BUF_BYTES;
        g_audio.headers[i].dwFlags = WHDR_DONE;
    }
    LeaveCriticalSection(&g_audio.lock);

    bool got_any_audio = false;
    bool eof = false;

    while (!InterlockedCompareExchange(&g_audio.stop_req, 0, 0) && !eof) {
        // Find a free buffer slot
        int slot = -1;
        for (int i = 0; i < IT_NUM_BUFS; i++) {
            if (g_audio.headers[i].dwFlags & WHDR_DONE) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            WaitForSingleObject(ev, 40);
            continue;
        }

        // Unprepare if previously prepared
        if (g_audio.headers[slot].dwFlags & WHDR_PREPARED) {
            waveOutUnprepareHeader(hwo, &g_audio.headers[slot], sizeof(WAVEHDR));
        }

        // Fill buffer from ffmpeg pipe
        LONG target_chunk = InterlockedCompareExchange(&g_audio.chunk_bytes, 0, 0);
        if (target_chunk < 1024) target_chunk = 4096;
        if (target_chunk > IT_BUF_BYTES) target_chunk = IT_BUF_BYTES;
        size_t filled = 0;
        while (filled < (size_t)target_chunk && !InterlockedCompareExchange(&g_audio.stop_req, 0, 0)) {
            DWORD got = 0;
            BOOL rok = ReadFile(pipe_r, g_audio.buffers[slot] + filled, (DWORD)((size_t)target_chunk - filled), &got, NULL);
            if (!rok || got == 0) {
                eof = true;
                break;
            }
            filled += got;
        }

        if (InterlockedCompareExchange(&g_audio.stop_req, 0, 0)) break;

        // Align to 4-byte stereo 16-bit frame
        filled &= ~((size_t)3);
        if (filled == 0) {
            if (eof) break;
            continue;
        }

        if (!got_any_audio) {
            got_any_audio = true;
            if (!InterlockedCompareExchange(&g_audio.paused, 0, 0)) {
                InterlockedExchange(&g_audio.state, IT_STATE_PLAYING);
            }
        }

        // Apply real-time volume scaling & compute live 5-band visualizer levels
        LONG vol_m = InterlockedCompareExchange(&g_audio.volume_milli, 0, 0);
        if (vol_m < 0) vol_m = 0;
        if (vol_m > 1000) vol_m = 1000;
        int16_t *pcm = (int16_t *)g_audio.buffers[slot];
        size_t total_samples = filled / 2;
        if (vol_m < 1000) {
            float gain = (float)vol_m / 1000.0f;
            // Perceptual curve (quadratic blend)
            gain = gain * gain;
            for (size_t s = 0; s < total_samples; s++) {
                float v = (float)pcm[s] * gain;
                if (v > 32767.0f) v = 32767.0f;
                if (v < -32768.0f) v = -32768.0f;
                pcm[s] = (int16_t)v;
            }
        }
        if (!InterlockedCompareExchange(&g_audio.paused, 0, 0)) {
            update_bands_from_pcm(pcm, total_samples / 2);
        }

        g_audio.headers[slot].lpData = (LPSTR)g_audio.buffers[slot];
        g_audio.headers[slot].dwBufferLength = (DWORD)filled;
        g_audio.headers[slot].dwFlags = 0;
        waveOutPrepareHeader(hwo, &g_audio.headers[slot], sizeof(WAVEHDR));
        waveOutWrite(hwo, &g_audio.headers[slot], sizeof(WAVEHDR));
        InterlockedExchangeAdd64(&g_audio.played_bytes, (LONG64)filled);
    }

    // Drain remaining waveOut buffers on natural EOF
    if (!InterlockedCompareExchange(&g_audio.stop_req, 0, 0) && got_any_audio) {
        for (;;) {
            if (InterlockedCompareExchange(&g_audio.stop_req, 0, 0)) break;
            bool any_playing = false;
            for (int i = 0; i < IT_NUM_BUFS; i++) {
                if ((g_audio.headers[i].dwFlags & WHDR_PREPARED) && !(g_audio.headers[i].dwFlags & WHDR_DONE)) {
                    any_playing = true;
                    break;
                }
            }
            if (!any_playing) break;
            WaitForSingleObject(ev, 40);
        }
    }

    bool stopped_by_user = InterlockedCompareExchange(&g_audio.stop_req, 0, 0) != 0;

    EnterCriticalSection(&g_audio.lock);
    terminate_child_locked();
    close_waveout_locked();
    LeaveCriticalSection(&g_audio.lock);

    reset_bands();

    if (InterlockedCompareExchange(&g_audio.generation, 0, 0) == my_gen) {
        if (stopped_by_user) {
            InterlockedExchange(&g_audio.state, IT_STATE_STOPPED);
        } else if (got_any_audio) {
            InterlockedExchange(&g_audio.state, IT_STATE_ENDED);
        } else {
            InterlockedExchange(&g_audio.state, IT_STATE_ERROR);
        }
    }
    return 0;
}

static void stop_internal(void) {
    if (!g_audio.initialized) return;
    InterlockedIncrement(&g_audio.generation);
    InterlockedExchange(&g_audio.stop_req, 1);

    HANDLE wt = NULL;
    EnterCriticalSection(&g_audio.lock);
    if (g_audio.hwo) {
        waveOutReset(g_audio.hwo);
    }
    if (g_audio.buf_event) {
        SetEvent(g_audio.buf_event);
    }
    terminate_child_locked();
    wt = g_audio.worker_thread;
    g_audio.worker_thread = NULL;
    LeaveCriticalSection(&g_audio.lock);

    if (wt) {
        WaitForSingleObject(wt, 1500);
        CloseHandle(wt);
    }

    EnterCriticalSection(&g_audio.lock);
    close_waveout_locked();
    LeaveCriticalSection(&g_audio.lock);

    InterlockedExchange(&g_audio.paused, 0);
    InterlockedExchange(&g_audio.state, IT_STATE_STOPPED);
    reset_bands();
}

int32_t it_audio_init(void) {
    if (!g_audio.initialized) {
        ZeroMemory(&g_audio, sizeof(g_audio));
        InitializeCriticalSection(&g_audio.lock);
        InitializeCriticalSection(&g_audio.op_lock);
        g_audio.volume_milli = 850;
        g_audio.state = IT_STATE_STOPPED;
        g_audio.initialized = true;
    }
    return 0;
}

void it_audio_shutdown(void) {
    if (!g_audio.initialized) return;
    EnterCriticalSection(&g_audio.op_lock);
    stop_internal();
    LeaveCriticalSection(&g_audio.op_lock);
    DeleteCriticalSection(&g_audio.op_lock);
    DeleteCriticalSection(&g_audio.lock);
    g_audio.initialized = false;
}

void it_audio_stop(void) {
    if (!g_audio.initialized) return;
    EnterCriticalSection(&g_audio.op_lock);
    stop_internal();
    LeaveCriticalSection(&g_audio.op_lock);
}

int32_t it_audio_play(
    const char *url_ptr,
    size_t url_len,
    int64_t seek_ms,
    float tempo,
    float pitch_semitones,
    int32_t skip_silence,
    int32_t normalize,
    float volume,
    int32_t eq_preset,
    float eq_bass_db,
    float eq_treble_db,
    int32_t buffer_frames
) {
    if (!g_audio.initialized) it_audio_init();
    if (!url_ptr || url_len == 0) return -1;

    EnterCriticalSection(&g_audio.op_lock);
    stop_internal();

    // Clamp parameters safely
    if (seek_ms < 0) seek_ms = 0;
    if (tempo < 0.5f) tempo = 0.5f;
    if (tempo > 2.0f) tempo = 2.0f;
    if (pitch_semitones < -12.0f) pitch_semitones = -12.0f;
    if (pitch_semitones > 12.0f) pitch_semitones = 12.0f;
    if (volume < 0.0f) volume = 0.0f;
    if (volume > 1.0f) volume = 1.0f;
    if (eq_bass_db < -12.0f) eq_bass_db = -12.0f;
    if (eq_bass_db > 12.0f) eq_bass_db = 12.0f;
    if (eq_treble_db < -12.0f) eq_treble_db = -12.0f;
    if (eq_treble_db > 12.0f) eq_treble_db = 12.0f;
    if (buffer_frames < 256) buffer_frames = 256;
    if (buffer_frames > 4096) buffer_frames = 4096;

    InterlockedExchange(&g_audio.chunk_bytes, (LONG)(buffer_frames * 4));
    InterlockedExchange(&g_audio.volume_milli, (LONG)(volume * 1000.0f));
    InterlockedExchange64(&g_audio.seek_ms, seek_ms);
    InterlockedExchange64(&g_audio.played_bytes, 0);
    InterlockedExchange(&g_audio.stop_req, 0);
    InterlockedExchange(&g_audio.paused, 0);

    // Convert UTF-8 URL/path to UTF-16
    int wlen = MultiByteToWideChar(CP_UTF8, 0, url_ptr, (int)url_len, NULL, 0);
    if (wlen <= 0 || wlen > 4000) {
        LeaveCriticalSection(&g_audio.op_lock);
        return -2;
    }
    wchar_t wurl[4096];
    MultiByteToWideChar(CP_UTF8, 0, url_ptr, (int)url_len, wurl, 4095);
    wurl[wlen] = 0;

    // Build audio filter chain
    wchar_t af[1024];
    af[0] = 0;
    bool has_af = false;

    double pitch_ratio = pow(2.0, (double)pitch_semitones / 12.0);
    double adj_tempo = (double)tempo / pitch_ratio;

    if (fabs(pitch_semitones) > 0.05) {
        int new_sr = (int)(IT_SAMPLE_RATE * pitch_ratio);
        if (new_sr < 8000) new_sr = 8000;
        if (new_sr > 192000) new_sr = 192000;
        swprintf(af, 1024, L"asetrate=%d,aresample=%d", new_sr, IT_SAMPLE_RATE);
        has_af = true;
    }

    if (fabs(adj_tempo - 1.0) > 0.01) {
        double rem = adj_tempo;
        while (rem > 2.0) {
            wcscat_s(af, 1024, has_af ? L",atempo=2.0" : L"atempo=2.0");
            has_af = true;
            rem /= 2.0;
        }
        while (rem < 0.5) {
            wcscat_s(af, 1024, has_af ? L",atempo=0.5" : L"atempo=0.5");
            has_af = true;
            rem *= 2.0;
        }
        wchar_t tbuf[64];
        swprintf(tbuf, 64, L"%satempo=%.3f", has_af ? L"," : L"", rem);
        wcscat_s(af, 1024, tbuf);
        has_af = true;
    }

    // Maple Simple Equalizer presets + Bass/Treble shelf sliders
    double preset_bass = 0.0, preset_mid = 0.0, preset_treble = 0.0;
    switch (eq_preset) {
        case 1: preset_bass = 5.5; preset_mid = -0.5; preset_treble = 1.0; break;  // Bass Boost
        case 2: preset_bass = -1.5; preset_mid = 4.0; preset_treble = 2.0; break;  // Vocal
        case 3: preset_bass = 3.5; preset_mid = -1.5; preset_treble = 3.5; break;  // Rock
        case 4: preset_bass = 4.5; preset_mid = -1.0; preset_treble = 4.0; break;  // Electronic
        case 5: preset_bass = 2.0; preset_mid = 1.5; preset_treble = 2.5; break;   // Jazz
        case 6: preset_bass = 1.5; preset_mid = 2.5; preset_treble = 2.0; break;   // Acoustic
        default: break; // Flat
    }
    double tot_bass = preset_bass + (double)eq_bass_db;
    double tot_treble = preset_treble + (double)eq_treble_db;
    if (tot_bass > 14.0) tot_bass = 14.0;
    if (tot_bass < -14.0) tot_bass = -14.0;
    if (tot_treble > 14.0) tot_treble = 14.0;
    if (tot_treble < -14.0) tot_treble = -14.0;

    if (fabs(tot_bass) > 0.25) {
        wchar_t eb[96];
        swprintf(eb, 96, L"%sbass=g=%.1f:f=110:w=0.8", has_af ? L"," : L"", tot_bass);
        wcscat_s(af, 1024, eb);
        has_af = true;
    }
    if (fabs(preset_mid) > 0.25) {
        wchar_t em[96];
        swprintf(em, 96, L"%sequalizer=f=1400:t=q:w=1.2:g=%.1f", has_af ? L"," : L"", preset_mid);
        wcscat_s(af, 1024, em);
        has_af = true;
    }
    if (fabs(tot_treble) > 0.25) {
        wchar_t et[96];
        swprintf(et, 96, L"%streble=g=%.1f:f=6500:w=0.8", has_af ? L"," : L"", tot_treble);
        wcscat_s(af, 1024, et);
        has_af = true;
    }
    // Gentle anti-clipping preamp headroom when boosting heavily
    double max_boost = tot_bass > tot_treble ? tot_bass : tot_treble;
    if (max_boost > 4.0) {
        double preamp = -(max_boost - 3.0) * 0.55;
        if (preamp < -6.0) preamp = -6.0;
        wchar_t pa[64];
        swprintf(pa, 64, L"%svolume=%.1fdB", has_af ? L"," : L"", preamp);
        wcscat_s(af, 1024, pa);
        has_af = true;
    }

    if (skip_silence) {
        wcscat_s(af, 1024, has_af
            ? L",silenceremove=stop_periods=-1:stop_duration=0.45:stop_threshold=-45dB"
            : L"silenceremove=stop_periods=-1:stop_duration=0.45:stop_threshold=-45dB");
        has_af = true;
    }

    if (normalize) {
        // Low-latency dynamic normalization (f=50ms, g=3 -> ~150ms lookahead instead of 2250ms!)
        wcscat_s(af, 1024, has_af ? L",dynaudnorm=f=50:g=3" : L"dynaudnorm=f=50:g=3");
        has_af = true;
    }

    bool is_http = (url_len >= 7 && (strncmp(url_ptr, "http://", 7) == 0 || strncmp(url_ptr, "https://", 8) == 0));

    wchar_t cmd[8192];
    double seek_s = (double)seek_ms / 1000.0;
    wchar_t seek_arg[64];
    if (seek_ms > 50) {
        swprintf(seek_arg, 64, L"-ss %.3f ", seek_s);
    } else {
        seek_arg[0] = 0;
    }
    if (has_af) {
        if (is_http) {
            swprintf(cmd, 8192,
                L"ffmpeg.exe -hide_banner -loglevel error -probesize 65536 -analyzeduration 500000 -fflags +nobuffer -reconnect 1 -reconnect_streamed 1 -reconnect_delay_max 3 -user_agent \"Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15\" %ls-i \"%ls\" -vn -af \"%ls\" -f s16le -ac 2 -ar 48000 pipe:1",
                seek_arg, wurl, af);
        } else {
            swprintf(cmd, 8192,
                L"ffmpeg.exe -hide_banner -loglevel error -probesize 65536 -analyzeduration 500000 %ls-i \"%ls\" -vn -af \"%ls\" -f s16le -ac 2 -ar 48000 pipe:1",
                seek_arg, wurl, af);
        }
    } else {
        if (is_http) {
            swprintf(cmd, 8192,
                L"ffmpeg.exe -hide_banner -loglevel error -probesize 65536 -analyzeduration 500000 -fflags +nobuffer -reconnect 1 -reconnect_streamed 1 -reconnect_delay_max 3 -user_agent \"Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15\" %ls-i \"%ls\" -vn -f s16le -ac 2 -ar 48000 pipe:1",
                seek_arg, wurl);
        } else {
            swprintf(cmd, 8192,
                L"ffmpeg.exe -hide_banner -loglevel error -probesize 65536 -analyzeduration 500000 %ls-i \"%ls\" -vn -f s16le -ac 2 -ar 48000 pipe:1",
                seek_arg, wurl);
        }
    }

    LONG gen = InterlockedIncrement(&g_audio.generation);
    InterlockedExchange(&g_audio.state, IT_STATE_BUFFERING);

    EnterCriticalSection(&g_audio.lock);
    wcsncpy(g_audio.cmd_line, cmd, 8191);
    g_audio.cmd_line[8191] = 0;
    g_audio.worker_thread = CreateThread(NULL, 0, audio_worker_proc, (LPVOID)(intptr_t)gen, 0, NULL);
    LeaveCriticalSection(&g_audio.lock);

    if (!g_audio.worker_thread) {
        InterlockedExchange(&g_audio.state, IT_STATE_ERROR);
        LeaveCriticalSection(&g_audio.op_lock);
        return -3;
    }
    LeaveCriticalSection(&g_audio.op_lock);
    return 0;
}

void it_audio_pause(void) {
    if (!g_audio.initialized) return;
    EnterCriticalSection(&g_audio.lock);
    if (g_audio.hwo && !InterlockedCompareExchange(&g_audio.paused, 0, 0)) {
        waveOutPause(g_audio.hwo);
        InterlockedExchange(&g_audio.paused, 1);
        InterlockedExchange(&g_audio.state, IT_STATE_PAUSED);
    }
    LeaveCriticalSection(&g_audio.lock);
    reset_bands();
}

void it_audio_resume(void) {
    if (!g_audio.initialized) return;
    EnterCriticalSection(&g_audio.lock);
    if (g_audio.hwo && InterlockedCompareExchange(&g_audio.paused, 0, 0)) {
        waveOutRestart(g_audio.hwo);
        InterlockedExchange(&g_audio.paused, 0);
        InterlockedExchange(&g_audio.state, IT_STATE_PLAYING);
    }
    LeaveCriticalSection(&g_audio.lock);
}

void it_audio_set_volume(float vol) {
    if (!g_audio.initialized) return;
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.0f) vol = 1.0f;
    InterlockedExchange(&g_audio.volume_milli, (LONG)(vol * 1000.0f));
}

int32_t it_audio_get_state(void) {
    if (!g_audio.initialized) return IT_STATE_STOPPED;
    return (int32_t)InterlockedCompareExchange(&g_audio.state, 0, 0);
}

int64_t it_audio_get_pos_ms(void) {
    if (!g_audio.initialized) return 0;
    LONG64 base = InterlockedCompareExchange64(&g_audio.seek_ms, 0, 0);
    LONG64 elapsed = 0;
    EnterCriticalSection(&g_audio.lock);
    if (g_audio.hwo) {
        MMTIME mmt;
        ZeroMemory(&mmt, sizeof(mmt));
        mmt.wType = TIME_BYTES;
        if (waveOutGetPosition(g_audio.hwo, &mmt, sizeof(mmt)) == MMSYSERR_NOERROR) {
            if (mmt.wType == TIME_BYTES) {
                elapsed = ((LONG64)mmt.u.cb * 1000LL) / (IT_SAMPLE_RATE * IT_CHANNELS * (IT_BITS / 8));
            } else if (mmt.wType == TIME_MS) {
                elapsed = (LONG64)mmt.u.ms;
            }
        }
    }
    LeaveCriticalSection(&g_audio.lock);
    return base + elapsed;
}

float it_audio_get_band(int32_t index) {
    if (!g_audio.initialized || index < 0 || index >= 5) return 0.0f;
    LONG m = InterlockedCompareExchange(&g_audio.band_milli[index], 0, 0);
    return (float)m / 1000.0f;
}
