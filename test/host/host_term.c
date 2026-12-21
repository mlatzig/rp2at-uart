/* host_term.c - see host_term.h. */
#include "host_term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>

#ifndef ENABLE_VIRTUAL_TERMINAL_INPUT
#define ENABLE_VIRTUAL_TERMINAL_INPUT 0x0200
#endif
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif

#define IN_CAP 4096u

static struct {
    CRITICAL_SECTION cs;
    uint8_t buf[IN_CAP];
    size_t head, count;
    bool started;
} q;
static DWORD saved_in_mode, saved_out_mode;
static UINT saved_cp, saved_icp;
static host_term_t *open_term;

static DWORD WINAPI reader(LPVOID arg)
{
    (void)arg;
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    uint8_t tmp[256];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(h, tmp, sizeof tmp, &n, NULL) || n == 0)
            return 0; /* EOF or error: the runner just gets no more input */
        for (DWORD i = 0; i < n;) {
            EnterCriticalSection(&q.cs);
            while (i < n && q.count < IN_CAP) {
                q.buf[(q.head + q.count) % IN_CAP] = tmp[i++];
                q.count++;
            }
            bool full = i < n;
            LeaveCriticalSection(&q.cs);
            if (full)
                Sleep(5); /* the consumer is behind: wait, never drop */
        }
    }
}

static BOOL WINAPI ctrl_handler(DWORD type)
{
    (void)type; /* Ctrl+C/Break, console close, logoff: restore the console and leave */
    if (open_term != NULL)
        ht_close(open_term);
    ExitProcess(130);
    return TRUE;
}

static void atexit_close(void)
{
    if (open_term != NULL)
        ht_close(open_term);
}

bool ht_open_stdio(host_term_t *t)
{
    memset(t, 0, sizeof *t);
    t->mode = 1;
    t->sock_listen = t->sock_client = (uintptr_t)INVALID_SOCKET;
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE), hout = GetStdHandle(STD_OUTPUT_HANDLE);
    t->console_in = GetConsoleMode(hin, &saved_in_mode) != 0;
    t->console_out = GetConsoleMode(hout, &saved_out_mode) != 0;
    if (t->console_out) {
        saved_cp = GetConsoleOutputCP();
        saved_icp = GetConsoleCP();
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleCP(CP_UTF8);
        SetConsoleCtrlHandler(ctrl_handler, TRUE);
        SetConsoleMode(hout, saved_out_mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
    if (t->console_in) /* raw: no line input, no echo, no Ctrl+C processing; arrows arrive as VT sequences */
        SetConsoleMode(hin, ENABLE_VIRTUAL_TERMINAL_INPUT);
    InitializeCriticalSection(&q.cs);
    q.started = true;
    HANDLE th = CreateThread(NULL, 0, reader, NULL, 0, NULL);
    if (th != NULL)
        CloseHandle(th);
    open_term = t;
    atexit(atexit_close);
    return true;
}

bool ht_open_tcp(host_term_t *t, unsigned port)
{
    memset(t, 0, sizeof *t);
    t->mode = 2;
    t->sock_listen = t->sock_client = (uintptr_t)INVALID_SOCKET;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "rp2atu_host: WSAStartup failed\n");
        return false;
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s == INVALID_SOCKET || bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, 1) != 0) {
        fprintf(stderr, "rp2atu_host: cannot listen on 127.0.0.1:%u\n", port);
        if (s != INVALID_SOCKET)
            closesocket(s);
        return false;
    }
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    t->sock_listen = (uintptr_t)s;
    fprintf(stderr, "listening on 127.0.0.1:%u\n", port);
    fflush(stderr);
    open_term = t;
    atexit(atexit_close);
    return true;
}

static void drop_client(host_term_t *t)
{
    if (t->sock_client != (uintptr_t)INVALID_SOCKET)
        closesocket((SOCKET)t->sock_client);
    t->sock_client = (uintptr_t)INVALID_SOCKET;
    t->has_client = false;
    t->out_len = 0;
}

bool ht_poll(host_term_t *t)
{
    if (t->mode != 2 || t->has_client)
        return false;
    SOCKET c = accept((SOCKET)t->sock_listen, NULL, NULL);
    if (c == INVALID_SOCKET)
        return false;
    u_long nb = 1;
    ioctlsocket(c, FIONBIO, &nb);
    int one = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    t->sock_client = (uintptr_t)c;
    t->has_client = true;
    t->iac_state = 0;
    t->first_seen = false;
    t->out_len = 0;
    return true;
}

bool ht_connected(const host_term_t *t)
{
    return t->mode == 1 || (t->mode == 2 && t->has_client);
}

/* Telnet IAC stripper: FF FF / FF xx (WILL/WONT/DO/DONT take one more byte) / FF FA ... FF F0. */
static size_t strip_iac(host_term_t *t, uint8_t *buf, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t b = buf[i];
        switch (t->iac_state) {
        case 0:
            if (b == 0xFF)
                t->iac_state = 1;
            else
                buf[o++] = b;
            break;
        case 1:
            if (b == 0xFA)
                t->iac_state = 2;
            else if (b >= 0xFB && b <= 0xFE)
                t->iac_state = 4;
            else
                t->iac_state = 0; /* FF FF (a data FF, dropped: term_in ignores it anyway) or a 2-byte command */
            break;
        case 2:
            if (b == 0xFF)
                t->iac_state = 3;
            break;
        case 3:
            t->iac_state = b == 0xF0 ? 0 : 2; /* FF F0 ends the subnegotiation */
            break;
        default: /* 4: the option byte */
            t->iac_state = 0;
            break;
        }
    }
    return o;
}

size_t ht_read(host_term_t *t, uint8_t *buf, size_t max)
{
    if (t->mode == 1) {
        if (!q.started)
            return 0;
        EnterCriticalSection(&q.cs);
        size_t n = q.count < max ? q.count : max;
        for (size_t i = 0; i < n; i++)
            buf[i] = q.buf[(q.head + i) % IN_CAP];
        q.head = (q.head + n) % IN_CAP;
        q.count -= n;
        LeaveCriticalSection(&q.cs);
        return n;
    }
    if (t->mode == 2 && t->has_client) {
        int n = recv((SOCKET)t->sock_client, (char *)buf, (int)max, 0);
        if (n > 0) {
            if (!t->first_seen) {
                t->first_seen = true;
                if (buf[0] == 0xFFu) { /* Telnet client: we do the echo and the characters, no line mode */
                    static const uint8_t offer[6] = {0xFF, 0xFB, 0x01, 0xFF, 0xFB, 0x03};
                    if (t->out_len + sizeof offer <= HT_OUT_CAP) {
                        memmove(t->out + sizeof offer, t->out, t->out_len);
                        memcpy(t->out, offer, sizeof offer);
                        t->out_len += sizeof offer;
                        ht_flush(t);
                    }
                }
            }
            return strip_iac(t, buf, (size_t)n);
        }
        if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK) {
            fprintf(stderr, "client disconnected\n");
            drop_client(t);
        }
    }
    return 0;
}

bool ht_out_pending(const host_term_t *t)
{
    return t->out_len != 0;
}

void ht_flush(host_term_t *t)
{
    if (t->mode != 2 || !t->has_client || t->out_len == 0)
        return;
    int n = send((SOCKET)t->sock_client, (const char *)t->out, (int)t->out_len, 0);
    if (n > 0) {
        memmove(t->out, t->out + n, t->out_len - (size_t)n);
        t->out_len -= (size_t)n;
    } else if (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK) {
        fprintf(stderr, "client disconnected\n");
        drop_client(t);
    }
}

void ht_send(host_term_t *t, const uint8_t *buf, size_t len)
{
    if (len == 0)
        return;
    if (t->mode == 1) {
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        while (len > 0) {
            DWORD w = 0;
            if (!WriteFile(h, buf, (DWORD)len, &w, NULL) || w == 0)
                return;
            buf += w;
            len -= w;
        }
        return;
    }
    if (t->mode == 2 && t->has_client) {
        if (len > HT_OUT_CAP - t->out_len)
            len = HT_OUT_CAP - t->out_len; /* not reached: the caller checks ht_out_pending */
        memcpy(t->out + t->out_len, buf, len);
        t->out_len += len;
        ht_flush(t);
    }
}

void ht_close(host_term_t *t)
{
    if (t->mode == 1) {
        if (t->console_out) {
            static const char reset[] = "\x1b[0m\x1b[?25h\x1b[25;1H\r\n";
            DWORD w;
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), reset, (DWORD)(sizeof reset - 1u), &w, NULL);
            SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), saved_out_mode);
            SetConsoleOutputCP(saved_cp);
            SetConsoleCP(saved_icp);
        }
        if (t->console_in)
            SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), saved_in_mode);
    } else if (t->mode == 2) {
        drop_client(t);
        if (t->sock_listen != (uintptr_t)INVALID_SOCKET)
            closesocket((SOCKET)t->sock_listen);
        t->sock_listen = (uintptr_t)INVALID_SOCKET;
        WSACleanup();
    }
    t->mode = 0;
    open_term = NULL;
}

#else /* not Windows: the interactive terminal is not available */

bool ht_open_stdio(host_term_t *t) { (void)t; return false; }
bool ht_open_tcp(host_term_t *t, unsigned port) { (void)t; (void)port; return false; }
bool ht_poll(host_term_t *t) { (void)t; return false; }
bool ht_connected(const host_term_t *t) { (void)t; return false; }
size_t ht_read(host_term_t *t, uint8_t *b, size_t m) { (void)t; (void)b; (void)m; return 0; }
bool ht_out_pending(const host_term_t *t) { (void)t; return false; }
void ht_send(host_term_t *t, const uint8_t *b, size_t n) { (void)t; (void)b; (void)n; }
void ht_flush(host_term_t *t) { (void)t; }
void ht_close(host_term_t *t) { (void)t; }

#endif
