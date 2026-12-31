// Native Windows low-RAM FFmpeg music video decoder for Euphony (Blood).
// Decodes 640x360 RGBA8888 @ 24 fps locked to it_audio_get_pos_ms() / it_audio_get_state().
// Zero memory overhead when stopped or in Song mode (buffers are freed immediately on stop).

#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IT_VID_W     640
#define IT_VID_H     360
#define IT_VID_FPS   24
#define IT_VID_BYTES (IT_VID_W * IT_VID_H * 4)

#define IT_ASTATE_STOPPED   0
#define IT_ASTATE_BUFFERING 1
#define IT_ASTATE_PLAYING   2
#define IT_ASTATE_PAUSED    3
#define IT_ASTATE_ENDED     4
#define IT_ASTATE_ERROR     5

extern int32_t it_audio_get_state(void);
extern int64_t it_audio_get_pos_ms(void);

typedef struct {
    CRITICAL_SECTION lock;
    CRITICAL_SECTION op_lock;
    bool initialized;
    volatile LONG active;
    volatile LONG stop_req;
    volatile LONG generation;
    volatile LONG64 frame_seq;
    int64_t start_ms;
    float tempo;

    HANDLE worker_thread;
    HANDLE child_proc;
    HANDLE pipe_read;

    // Dynamically allocated ONLY while video is actively decoding (0 bytes in Song mode!)
    uint8_t *front_buf;
    uint8_t *back_buf;
    wchar_t cmd_line[8192];
} VideoEngine;

static VideoEngine g_vid;

static void terminate_video_child_locked(void) {
    if (g_vid.pipe_read) {
        CloseHandle(g_vid.pipe_read);
        g_vid.pipe_read = NULL;
    }
    if (g_vid.child_proc) {
        TerminateProcess(g_vid.child_proc, 0);
        WaitForSingleObject(g_vid.child_proc, 250);
        CloseHandle(g_vid.child_proc);
        g_vid.child_proc = NULL;
    }
}

static bool read_exact_frame(HANDLE pipe_r, uint8_t *dst, size_t need) {
    size_t got_total = 0;
    while (got_total < need) {
        if (InterlockedCompareExchange(&g_vid.stop_req, 0, 0) != 0) return false;
        DWORD chunk = (DWORD)((need - got_total) > 65536 ? 65536 : (need - got_total));
        DWORD got = 0;
        BOOL ok = ReadFile(pipe_r, dst + got_total, chunk, &got, NULL);
        if (!ok || got == 0) return false;
        got_total += (size_t)got;
    }
    return true;
}

static DWORD WINAPI video_worker_proc(LPVOID arg) {
    LONG my_gen = (LONG)(intptr_t)arg;

    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE pipe_r = NULL, pipe_w = NULL;
    if (!CreatePipe(&pipe_r, &pipe_w, &sa, 1024 * 1024)) {
        InterlockedExchange(&g_vid.active, 0);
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
    si.hStdInput = (nul_h && nul_h != INVALID_HANDLE_VALUE) ? nul_h : INVALID_HANDLE_VALUE;
    si.hStdOutput = pipe_w;
    si.hStdError = (nul_h && nul_h != INVALID_HANDLE_VALUE) ? nul_h : INVALID_HANDLE_VALUE;

    wchar_t cmd_copy[8192];
    EnterCriticalSection(&g_vid.lock);
    wcsncpy(cmd_copy, g_vid.cmd_line, 8191);
    cmd_copy[8191] = 0;
    int64_t start_ms = g_vid.start_ms;
    float tempo = g_vid.tempo;
    LeaveCriticalSection(&g_vid.lock);
    if (tempo < 0.5f) tempo = 1.0f;
    if (tempo > 2.0f) tempo = 2.0f;

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    BOOL created = CreateProcessW(NULL, cmd_copy, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(pipe_w);
    if (nul_h && nul_h != INVALID_HANDLE_VALUE) CloseHandle(nul_h);

    if (!created) {
        CloseHandle(pipe_r);
        if (InterlockedCompareExchange(&g_vid.generation, 0, 0) == my_gen) {
            InterlockedExchange(&g_vid.active, 0);
        }
        return 2;
    }
    CloseHandle(pi.hThread);

    EnterCriticalSection(&g_vid.lock);
    if (InterlockedCompareExchange(&g_vid.stop_req, 0, 0) != 0 ||
        InterlockedCompareExchange(&g_vid.generation, 0, 0) != my_gen) {
        LeaveCriticalSection(&g_vid.lock);
        CloseHandle(pipe_r);
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hProcess);
        return 0;
    }
    g_vid.pipe_read = pipe_r;
    g_vid.child_proc = pi.hProcess;
    LeaveCriticalSection(&g_vid.lock);

    uint64_t frame_idx = 0;
    while (InterlockedCompareExchange(&g_vid.stop_req, 0, 0) == 0) {
        uint8_t *dst = NULL;
        EnterCriticalSection(&g_vid.lock);
        dst = g_vid.back_buf;
        LeaveCriticalSection(&g_vid.lock);
        if (!dst) break;

        if (!read_exact_frame(pipe_r, dst, IT_VID_BYTES)) {
            break;
        }

        // Frame 0 is presented immediately so the user sees video right away; subsequent frames lock to audio clock!
        if (frame_idx > 0) {
            double frame_offset_ms = ((double)frame_idx * 1000.0) / ((double)IT_VID_FPS * (double)tempo);
            int64_t target_ms = start_ms + (int64_t)frame_offset_ms;

            for (;;) {
                if (InterlockedCompareExchange(&g_vid.stop_req, 0, 0) != 0) break;
                int32_t ast = it_audio_get_state();
                if (ast == IT_ASTATE_PAUSED || ast == IT_ASTATE_BUFFERING) {
                    Sleep(18);
                    continue;
                }
                if (ast == IT_ASTATE_STOPPED || ast == IT_ASTATE_ENDED || ast == IT_ASTATE_ERROR) {
                    break;
                }
                int64_t apos = it_audio_get_pos_ms();
                int64_t ahead = target_ms - apos;
                if (ahead > 16) {
                    DWORD slp = (DWORD)(ahead > 28 ? 20 : (ahead - 6));
                    if (slp < 4) slp = 4;
                    Sleep(slp);
                    continue;
                }
                break;
            }
            if (InterlockedCompareExchange(&g_vid.stop_req, 0, 0) != 0) break;

            // Fast catch-up: if decoder fell > 90ms behind audio, skip uploading stale frame
            int32_t ast2 = it_audio_get_state();
            if (ast2 == IT_ASTATE_PLAYING && (target_ms + 90) < it_audio_get_pos_ms()) {
                frame_idx++;
                continue;
            }
        }

        // Atomically swap back_buf -> front_buf and bump frame_seq
        EnterCriticalSection(&g_vid.lock);
        if (g_vid.front_buf && g_vid.back_buf && InterlockedCompareExchange(&g_vid.stop_req, 0, 0) == 0) {
            uint8_t *tmp = g_vid.front_buf;
            g_vid.front_buf = g_vid.back_buf;
            g_vid.back_buf = tmp;
            InterlockedIncrement64(&g_vid.frame_seq);
        }
        LeaveCriticalSection(&g_vid.lock);
        frame_idx++;
    }

    EnterCriticalSection(&g_vid.lock);
    terminate_video_child_locked();
    LeaveCriticalSection(&g_vid.lock);

    if (InterlockedCompareExchange(&g_vid.generation, 0, 0) == my_gen) {
        InterlockedExchange(&g_vid.active, 0);
    }
    return 0;
}

static void stop_video_internal(void) {
    if (!g_vid.initialized) return;
    InterlockedIncrement(&g_vid.generation);
    InterlockedExchange(&g_vid.stop_req, 1);

    HANDLE wt = NULL;
    EnterCriticalSection(&g_vid.lock);
    terminate_video_child_locked();
    wt = g_vid.worker_thread;
    g_vid.worker_thread = NULL;
    LeaveCriticalSection(&g_vid.lock);

    if (wt) {
        WaitForSingleObject(wt, 1200);
        CloseHandle(wt);
    }

    // Free both RGBA frame buffers immediately -> 0 bytes RAM in Song mode!
    EnterCriticalSection(&g_vid.lock);
    if (g_vid.front_buf) { free(g_vid.front_buf); g_vid.front_buf = NULL; }
    if (g_vid.back_buf)  { free(g_vid.back_buf);  g_vid.back_buf  = NULL; }
    LeaveCriticalSection(&g_vid.lock);

    InterlockedExchange(&g_vid.active, 0);
}

int32_t it_video_init(void) {
    if (!g_vid.initialized) {
        ZeroMemory(&g_vid, sizeof(g_vid));
        InitializeCriticalSection(&g_vid.lock);
        InitializeCriticalSection(&g_vid.op_lock);
        g_vid.initialized = true;
    }
    return 0;
}

void it_video_shutdown(void) {
    if (!g_vid.initialized) return;
    EnterCriticalSection(&g_vid.op_lock);
    stop_video_internal();
    LeaveCriticalSection(&g_vid.op_lock);
    DeleteCriticalSection(&g_vid.op_lock);
    DeleteCriticalSection(&g_vid.lock);
    g_vid.initialized = false;
}

void it_video_stop(void) {
    if (!g_vid.initialized) return;
    EnterCriticalSection(&g_vid.op_lock);
    stop_video_internal();
    LeaveCriticalSection(&g_vid.op_lock);
}

int32_t it_video_start(const char *url_ptr, size_t url_len, int64_t seek_ms, float tempo) {
    if (!g_vid.initialized) it_video_init();
    if (!url_ptr || url_len == 0) return -1;

    EnterCriticalSection(&g_vid.op_lock);
    stop_video_internal();

    if (seek_ms < 0) seek_ms = 0;
    if (tempo < 0.5f) tempo = 0.5f;
    if (tempo > 2.0f) tempo = 2.0f;

    int wlen = MultiByteToWideChar(CP_UTF8, 0, url_ptr, (int)url_len, NULL, 0);
    if (wlen <= 0 || wlen > 4000) {
        LeaveCriticalSection(&g_vid.op_lock);
        return -2;
    }
    wchar_t wurl[4096];
    MultiByteToWideChar(CP_UTF8, 0, url_ptr, (int)url_len, wurl, 4095);
    wurl[wlen] = 0;

    uint8_t *fb = (uint8_t *)malloc(IT_VID_BYTES);
    uint8_t *bb = (uint8_t *)malloc(IT_VID_BYTES);
    if (!fb || !bb) {
        if (fb) free(fb);
        if (bb) free(bb);
        LeaveCriticalSection(&g_vid.op_lock);
        return -3;
    }
    ZeroMemory(fb, IT_VID_BYTES);

    wchar_t seek_arg[64];
    if (seek_ms > 50) {
        swprintf(seek_arg, 64, L"-ss %.3f ", (double)seek_ms / 1000.0);
    } else {
        seek_arg[0] = 0;
    }

    wchar_t cmd[8192];
    swprintf(cmd, 8192,
        L"ffmpeg.exe -hide_banner -loglevel error -threads 2 -probesize 131072 -analyzeduration 500000 -fflags +nobuffer -reconnect 1 -reconnect_streamed 1 -reconnect_delay_max 3 -user_agent \"Mozilla/5.0 (Macintosh; Intel Mac OS X 15_7_3) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15\" %ls-i \"%ls\" -an -vf \"scale=%d:%d:force_original_aspect_ratio=decrease,pad=%d:%d:(ow-iw)/2:(oh-ih)/2:black,fps=%d\" -f rawvideo -pix_fmt rgba pipe:1",
        seek_arg, wurl, IT_VID_W, IT_VID_H, IT_VID_W, IT_VID_H, IT_VID_FPS);

    LONG gen = InterlockedIncrement(&g_vid.generation);
    InterlockedExchange(&g_vid.stop_req, 0);
    InterlockedExchange(&g_vid.active, 1);

    EnterCriticalSection(&g_vid.lock);
    g_vid.front_buf = fb;
    g_vid.back_buf = bb;
    g_vid.start_ms = seek_ms;
    g_vid.tempo = tempo;
    wcsncpy(g_vid.cmd_line, cmd, 8191);
    g_vid.cmd_line[8191] = 0;
    g_vid.worker_thread = CreateThread(NULL, 0, video_worker_proc, (LPVOID)(intptr_t)gen, 0, NULL);
    LeaveCriticalSection(&g_vid.lock);

    if (!g_vid.worker_thread) {
        stop_video_internal();
        LeaveCriticalSection(&g_vid.op_lock);
        return -4;
    }

    LeaveCriticalSection(&g_vid.op_lock);
    return 0;
}

uint64_t it_video_poll_frame(uint8_t *dst, size_t dst_cap, uint64_t last_seq) {
    if (!g_vid.initialized || !dst || dst_cap < IT_VID_BYTES) return 0;
    uint64_t cur = (uint64_t)InterlockedCompareExchange64(&g_vid.frame_seq, 0, 0);
    if (cur == 0 || cur == last_seq) return 0;

    uint64_t ret = 0;
    EnterCriticalSection(&g_vid.lock);
    if (g_vid.front_buf) {
        memcpy(dst, g_vid.front_buf, IT_VID_BYTES);
        ret = (uint64_t)InterlockedCompareExchange64(&g_vid.frame_seq, 0, 0);
    }
    LeaveCriticalSection(&g_vid.lock);
    return ret;
}

int32_t it_video_is_active(void) {
    if (!g_vid.initialized) return 0;
    return (int32_t)InterlockedCompareExchange(&g_vid.active, 0, 0);
}

int32_t it_video_width(void) {
    return IT_VID_W;
}

int32_t it_video_height(void) {
    return IT_VID_H;
}
