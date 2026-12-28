// Native Windows Discord Rich Presence IPC client (\\.\pipe\discord-ipc-0..9)
// Zero external DLLs; runs on a dedicated non-blocking background thread so the UI never stalls.
// Supports Activity Type 2 ("Listening to"), status_display_type (App / Artist / Track),
// customizable details/state/tooltip, album cover art HTTPS URLs, live timestamps, and buttons.

#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IT_RPC_OP_HANDSHAKE 0
#define IT_RPC_OP_FRAME     1
#define IT_RPC_OP_CLOSE     2
#define IT_RPC_OP_PING      3
#define IT_RPC_OP_PONG      4

typedef struct {
    bool enabled;
    bool has_activity;
    char client_id[64];
    char details[256];
    char state[256];
    char large_image[512];
    char large_text[256];
    char small_image[128];
    char small_text[128];
    char btn_label[64];
    char btn_url[512];
    int32_t status_display_type; // 0 = app name, 1 = state (artist), 2 = details (track)
    int64_t start_ts;            // unix seconds, <= 0 to omit
    int64_t end_ts;              // unix seconds, <= 0 to omit
} DiscordPayload;

typedef struct {
    CRITICAL_SECTION lock;
    bool initialized;
    volatile LONG stop_req;
    volatile LONG connected;
    volatile LONG dirty;
    HANDLE wake_event;
    HANDLE worker_thread;
    HANDLE pipe;
    char connected_client_id[64];
    uint32_t nonce_seq;
    DiscordPayload desired;
} DiscordState;

static DiscordState g_rpc;

static void copy_slice(char *dst, size_t dst_cap, const char *src, size_t src_len) {
    if (dst_cap == 0) return;
    if (!src || src_len == 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = src_len < (dst_cap - 1) ? src_len : (dst_cap - 1);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static size_t json_append_raw(char *buf, size_t cap, size_t pos, const char *s) {
    if (!s) return pos;
    while (*s && pos + 1 < cap) {
        buf[pos++] = *s++;
    }
    buf[pos] = '\0';
    return pos;
}

static size_t json_append_escaped(char *buf, size_t cap, size_t pos, const char *s) {
    pos = json_append_raw(buf, cap, pos, "\"");
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p && pos + 8 < cap; p++) {
            unsigned char c = *p;
            if (c == '"') {
                buf[pos++] = '\\'; buf[pos++] = '"';
            } else if (c == '\\') {
                buf[pos++] = '\\'; buf[pos++] = '\\';
            } else if (c == '\n') {
                buf[pos++] = '\\'; buf[pos++] = 'n';
            } else if (c == '\r') {
                buf[pos++] = '\\'; buf[pos++] = 'r';
            } else if (c == '\t') {
                buf[pos++] = '\\'; buf[pos++] = 't';
            } else if (c < 0x20) {
                // Skip control chars
            } else {
                buf[pos++] = (char)c;
            }
        }
    }
    pos = json_append_raw(buf, cap, pos, "\"");
    return pos;
}

static bool pipe_write_all(HANDLE h, const void *data, DWORD len) {
    const uint8_t *p = (const uint8_t *)data;
    DWORD rem = len;
    while (rem > 0) {
        DWORD written = 0;
        if (!WriteFile(h, p, rem, &written, NULL) || written == 0) {
            return false;
        }
        p += written;
        rem -= written;
    }
    return true;
}

static bool pipe_read_all(HANDLE h, void *data, DWORD len) {
    uint8_t *p = (uint8_t *)data;
    DWORD rem = len;
    while (rem > 0) {
        DWORD got = 0;
        if (!ReadFile(h, p, rem, &got, NULL) || got == 0) {
            return false;
        }
        p += got;
        rem -= got;
    }
    return true;
}

static bool rpc_send_frame(HANDLE h, uint32_t opcode, const char *json) {
    uint32_t len = (uint32_t)strlen(json);
    uint32_t hdr[2] = { opcode, len };
    if (!pipe_write_all(h, hdr, 8)) return false;
    if (len > 0 && !pipe_write_all(h, json, len)) return false;
    return true;
}

static void rpc_drain_available(HANDLE h) {
    DWORD avail = 0;
    while (PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL) && avail >= 8) {
        uint32_t hdr[2] = {0, 0};
        if (!pipe_read_all(h, hdr, 8)) break;
        uint32_t plen = hdr[1];
        if (plen > (1u << 20)) break;
        char scratch[1024];
        uint32_t left = plen;
        while (left > 0) {
            DWORD chunk = left > sizeof(scratch) ? (DWORD)sizeof(scratch) : (DWORD)left;
            if (!pipe_read_all(h, scratch, chunk)) return;
            left -= chunk;
        }
        // Reply to PING with PONG
        if (hdr[0] == IT_RPC_OP_PING) {
            rpc_send_frame(h, IT_RPC_OP_PONG, "{}");
        }
    }
}

static void rpc_close_pipe(void) {
    if (g_rpc.pipe && g_rpc.pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(g_rpc.pipe);
    }
    g_rpc.pipe = INVALID_HANDLE_VALUE;
    g_rpc.connected_client_id[0] = '\0';
    InterlockedExchange(&g_rpc.connected, 0);
}

static bool rpc_try_connect(const char *client_id) {
    if (!client_id || strlen(client_id) < 6) return false;
    rpc_close_pipe();

    for (int i = 0; i < 10; i++) {
        if (InterlockedCompareExchange(&g_rpc.stop_req, 0, 0) != 0) return false;
        wchar_t path[64];
        swprintf(path, 64, L"\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE h = CreateFileW(
            path,
            GENERIC_READ | GENERIC_WRITE,
            0,
            NULL,
            OPEN_EXISTING,
            0,
            NULL
        );
        if (h != INVALID_HANDLE_VALUE) {
            char hs[256];
            size_t pos = 0;
            pos = json_append_raw(hs, sizeof(hs), pos, "{\"v\":1,\"client_id\":");
            pos = json_append_escaped(hs, sizeof(hs), pos, client_id);
            pos = json_append_raw(hs, sizeof(hs), pos, "}");
            if (!rpc_send_frame(h, IT_RPC_OP_HANDSHAKE, hs)) {
                CloseHandle(h);
                continue;
            }
            // Wait briefly for READY frame
            Sleep(60);
            rpc_drain_available(h);
            g_rpc.pipe = h;
            strncpy(g_rpc.connected_client_id, client_id, sizeof(g_rpc.connected_client_id) - 1);
            g_rpc.connected_client_id[sizeof(g_rpc.connected_client_id) - 1] = '\0';
            InterlockedExchange(&g_rpc.connected, 1);
            return true;
        }
    }
    return false;
}

static bool rpc_send_activity(const DiscordPayload *p) {
    if (g_rpc.pipe == INVALID_HANDLE_VALUE) return false;

    char json[4096];
    size_t pos = 0;
    DWORD pid = GetCurrentProcessId();
    uint32_t nonce = ++g_rpc.nonce_seq;

    char head[128];
    snprintf(head, sizeof(head), "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu,", (unsigned long)pid);
    pos = json_append_raw(json, sizeof(json), pos, head);

    if (!p->has_activity || !p->enabled) {
        pos = json_append_raw(json, sizeof(json), pos, "\"activity\":null}");
    } else {
        char act_hdr[128];
        int32_t sdt = p->status_display_type;
        if (sdt < 0 || sdt > 2) sdt = 0;
        snprintf(act_hdr, sizeof(act_hdr), "\"activity\":{\"type\":2,\"status_display_type\":%d", (int)sdt);
        pos = json_append_raw(json, sizeof(json), pos, act_hdr);

        // Discord requires strings >= 2 bytes when present
        if (strlen(p->details) >= 2) {
            pos = json_append_raw(json, sizeof(json), pos, ",\"details\":");
            pos = json_append_escaped(json, sizeof(json), pos, p->details);
        } else if (strlen(p->details) == 1) {
            char pad[4] = { p->details[0], ' ', '\0', '\0' };
            pos = json_append_raw(json, sizeof(json), pos, ",\"details\":");
            pos = json_append_escaped(json, sizeof(json), pos, pad);
        }

        if (strlen(p->state) >= 2) {
            pos = json_append_raw(json, sizeof(json), pos, ",\"state\":");
            pos = json_append_escaped(json, sizeof(json), pos, p->state);
        } else if (strlen(p->state) == 1) {
            char pad[4] = { p->state[0], ' ', '\0', '\0' };
            pos = json_append_raw(json, sizeof(json), pos, ",\"state\":");
            pos = json_append_escaped(json, sizeof(json), pos, pad);
        }

        if (p->start_ts > 0 || p->end_ts > 0) {
            pos = json_append_raw(json, sizeof(json), pos, ",\"timestamps\":{");
            bool first = true;
            if (p->start_ts > 0) {
                char tb[64];
                snprintf(tb, sizeof(tb), "\"start\":%lld", (long long)p->start_ts);
                pos = json_append_raw(json, sizeof(json), pos, tb);
                first = false;
            }
            if (p->end_ts > 0) {
                char tb[64];
                snprintf(tb, sizeof(tb), "%s\"end\":%lld", first ? "" : ",", (long long)p->end_ts);
                pos = json_append_raw(json, sizeof(json), pos, tb);
            }
            pos = json_append_raw(json, sizeof(json), pos, "}");
        }

        bool has_li = strlen(p->large_image) >= 2;
        bool has_lt = strlen(p->large_text) >= 2;
        bool has_si = strlen(p->small_image) >= 2;
        bool has_st = strlen(p->small_text) >= 2;
        if (has_li || has_lt || has_si || has_st) {
            pos = json_append_raw(json, sizeof(json), pos, ",\"assets\":{");
            bool first = true;
            if (has_li) {
                pos = json_append_raw(json, sizeof(json), pos, "\"large_image\":");
                pos = json_append_escaped(json, sizeof(json), pos, p->large_image);
                first = false;
            }
            if (has_lt) {
                pos = json_append_raw(json, sizeof(json), pos, first ? "\"large_text\":" : ",\"large_text\":");
                pos = json_append_escaped(json, sizeof(json), pos, p->large_text);
                first = false;
            }
            if (has_si) {
                pos = json_append_raw(json, sizeof(json), pos, first ? "\"small_image\":" : ",\"small_image\":");
                pos = json_append_escaped(json, sizeof(json), pos, p->small_image);
                first = false;
            }
            if (has_st) {
                pos = json_append_raw(json, sizeof(json), pos, first ? "\"small_text\":" : ",\"small_text\":");
                pos = json_append_escaped(json, sizeof(json), pos, p->small_text);
            }
            pos = json_append_raw(json, sizeof(json), pos, "}");
        }

        if (strlen(p->btn_label) >= 2 && strlen(p->btn_url) >= 8) {
            pos = json_append_raw(json, sizeof(json), pos, ",\"buttons\":[{\"label\":");
            pos = json_append_escaped(json, sizeof(json), pos, p->btn_label);
            pos = json_append_raw(json, sizeof(json), pos, ",\"url\":");
            pos = json_append_escaped(json, sizeof(json), pos, p->btn_url);
            pos = json_append_raw(json, sizeof(json), pos, "}]");
        }

        pos = json_append_raw(json, sizeof(json), pos, "}}");
    }

    char tail[64];
    snprintf(tail, sizeof(tail), ",\"nonce\":\"it-%u\"}", nonce);
    pos = json_append_raw(json, sizeof(json), pos, tail);

    if (!rpc_send_frame(g_rpc.pipe, IT_RPC_OP_FRAME, json)) {
        rpc_close_pipe();
        return false;
    }
    Sleep(20);
    rpc_drain_available(g_rpc.pipe);
    return true;
}

static DWORD WINAPI discord_worker_proc(LPVOID arg) {
    (void)arg;
    ULONGLONG last_connect_try = 0;

    while (!InterlockedCompareExchange(&g_rpc.stop_req, 0, 0)) {
        WaitForSingleObject(g_rpc.wake_event, 2000);
        if (InterlockedCompareExchange(&g_rpc.stop_req, 0, 0)) break;

        DiscordPayload snap;
        bool is_dirty = (InterlockedExchange(&g_rpc.dirty, 0) != 0);
        EnterCriticalSection(&g_rpc.lock);
        snap = g_rpc.desired;
        LeaveCriticalSection(&g_rpc.lock);

        if (!snap.enabled) {
            if (g_rpc.pipe != INVALID_HANDLE_VALUE) {
                DiscordPayload clr = snap;
                clr.has_activity = false;
                rpc_send_activity(&clr);
                rpc_close_pipe();
            }
            continue;
        }

        // Reconnect if client_id changed or not connected
        bool need_conn = (g_rpc.pipe == INVALID_HANDLE_VALUE) ||
                         (strcmp(g_rpc.connected_client_id, snap.client_id) != 0);
        if (need_conn) {
            ULONGLONG now = GetTickCount64();
            if (is_dirty || now - last_connect_try >= 3500) {
                last_connect_try = now;
                if (rpc_try_connect(snap.client_id)) {
                    is_dirty = true;
                }
            }
        }

        if (g_rpc.pipe != INVALID_HANDLE_VALUE) {
            rpc_drain_available(g_rpc.pipe);
            if (is_dirty) {
                rpc_send_activity(&snap);
            }
        }
    }

    if (g_rpc.pipe != INVALID_HANDLE_VALUE) {
        DiscordPayload clr;
        ZeroMemory(&clr, sizeof(clr));
        rpc_send_activity(&clr);
        rpc_close_pipe();
    }
    return 0;
}

int32_t it_discord_init(void) {
    if (g_rpc.initialized) return 0;
    ZeroMemory(&g_rpc, sizeof(g_rpc));
    InitializeCriticalSection(&g_rpc.lock);
    g_rpc.pipe = INVALID_HANDLE_VALUE;
    g_rpc.wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_rpc.initialized = true;
    g_rpc.worker_thread = CreateThread(NULL, 0, discord_worker_proc, NULL, 0, NULL);
    return 0;
}

void it_discord_shutdown(void) {
    if (!g_rpc.initialized) return;
    InterlockedExchange(&g_rpc.stop_req, 1);
    if (g_rpc.wake_event) SetEvent(g_rpc.wake_event);
    if (g_rpc.worker_thread) {
        WaitForSingleObject(g_rpc.worker_thread, 250);
        CloseHandle(g_rpc.worker_thread);
        g_rpc.worker_thread = NULL;
    }
    if (g_rpc.wake_event) {
        CloseHandle(g_rpc.wake_event);
        g_rpc.wake_event = NULL;
    }
    DeleteCriticalSection(&g_rpc.lock);
    g_rpc.initialized = false;
}

void it_discord_clear(int32_t keep_enabled) {
    if (!g_rpc.initialized) return;
    EnterCriticalSection(&g_rpc.lock);
    g_rpc.desired.enabled = (keep_enabled != 0);
    g_rpc.desired.has_activity = false;
    LeaveCriticalSection(&g_rpc.lock);
    InterlockedExchange(&g_rpc.dirty, 1);
    if (g_rpc.wake_event) SetEvent(g_rpc.wake_event);
}

void it_discord_set_activity(
    int32_t enabled,
    const char *client_id_ptr, size_t client_id_len,
    const char *details_ptr, size_t details_len,
    const char *state_ptr, size_t state_len,
    const char *large_img_ptr, size_t large_img_len,
    const char *large_txt_ptr, size_t large_txt_len,
    const char *small_img_ptr, size_t small_img_len,
    const char *small_txt_ptr, size_t small_txt_len,
    const char *btn_label_ptr, size_t btn_label_len,
    const char *btn_url_ptr, size_t btn_url_len,
    int32_t status_display_type,
    int64_t start_ts,
    int64_t end_ts
) {
    if (!g_rpc.initialized) it_discord_init();
    EnterCriticalSection(&g_rpc.lock);
    g_rpc.desired.enabled = (enabled != 0);
    g_rpc.desired.has_activity = (enabled != 0);
    copy_slice(g_rpc.desired.client_id, sizeof(g_rpc.desired.client_id), client_id_ptr, client_id_len);
    copy_slice(g_rpc.desired.details, sizeof(g_rpc.desired.details), details_ptr, details_len);
    copy_slice(g_rpc.desired.state, sizeof(g_rpc.desired.state), state_ptr, state_len);
    copy_slice(g_rpc.desired.large_image, sizeof(g_rpc.desired.large_image), large_img_ptr, large_img_len);
    copy_slice(g_rpc.desired.large_text, sizeof(g_rpc.desired.large_text), large_txt_ptr, large_txt_len);
    copy_slice(g_rpc.desired.small_image, sizeof(g_rpc.desired.small_image), small_img_ptr, small_img_len);
    copy_slice(g_rpc.desired.small_text, sizeof(g_rpc.desired.small_text), small_txt_ptr, small_txt_len);
    copy_slice(g_rpc.desired.btn_label, sizeof(g_rpc.desired.btn_label), btn_label_ptr, btn_label_len);
    copy_slice(g_rpc.desired.btn_url, sizeof(g_rpc.desired.btn_url), btn_url_ptr, btn_url_len);
    g_rpc.desired.status_display_type = status_display_type;
    g_rpc.desired.start_ts = start_ts;
    g_rpc.desired.end_ts = end_ts;
    LeaveCriticalSection(&g_rpc.lock);
    InterlockedExchange(&g_rpc.dirty, 1);
    if (g_rpc.wake_event) SetEvent(g_rpc.wake_event);
}

int32_t it_discord_is_connected(void) {
    if (!g_rpc.initialized) return 0;
    return (int32_t)InterlockedCompareExchange(&g_rpc.connected, 0, 0);
}
