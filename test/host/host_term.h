/* host_term.h - the interactive terminal of rp2atu_host (rp2at-uart H1 task 6): the console (stdin/stdout) or one TCP
 * client on 127.0.0.1 (PuTTY "Raw" or "Telnet"). Windows only (Win32 console API, Winsock2).
 *
 * Output: ht_send() hands bytes to the terminal; whatever the TCP socket does not take at once stays in an internal
 * buffer (never dropped) and goes out on later ht_send/ht_flush calls. A producer calls ht_out_pending() first and only
 * produces new output when it is false. Input: ht_read() returns the bytes received so far (stdin: queued by a reader
 * thread; TCP: Telnet IAC sequences are stripped; a client whose first byte is IAC is a Telnet client and gets, once,
 * IAC WILL ECHO + IAC WILL SUPPRESS-GO-AHEAD in front of the pending output so it drops its local echo and line mode;
 * a Raw client never gets any of it). */
#ifndef RP2ATU_HOST_TERM_H
#define RP2ATU_HOST_TERM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HT_OUT_CAP 8192u

typedef struct {
    int mode;                           /* 0 = none, 1 = stdio, 2 = tcp */
    bool console_in, console_out;       /* the std handles are consoles (VT modes set) */
    uintptr_t sock_listen, sock_client; /* SOCKET values (INVALID_SOCKET = ~0) */
    bool has_client;
    int iac_state;                      /* Telnet stripper state (host_term.c) */
    bool first_seen;                    /* the client has sent its first byte (Telnet detection) */
    uint8_t out[HT_OUT_CAP];
    size_t out_len;
} host_term_t;

/* stdio terminal: console modes (VT output, UTF-8, raw VT input) if the handles are consoles; starts the stdin reader. */
bool ht_open_stdio(host_term_t *t);
/* TCP terminal: listens on 127.0.0.1:port (prints "listening on 127.0.0.1:<port>" to stderr). */
bool ht_open_tcp(host_term_t *t, unsigned port);
/* Accepts a client if none is connected; returns true once when a new client has just connected. stdio: never. */
bool ht_poll(host_term_t *t);
/* TCP: a client is connected; stdio: always true. */
bool ht_connected(const host_term_t *t);
/* Non-blocking: up to max input bytes; 0 if none. A closed TCP client is detected here. */
size_t ht_read(host_term_t *t, uint8_t *buf, size_t max);
bool ht_out_pending(const host_term_t *t);
/* len <= HT_OUT_CAP - pending bytes (the caller checks ht_out_pending first); without a client the bytes are dropped. */
void ht_send(host_term_t *t, const uint8_t *buf, size_t len);
void ht_flush(host_term_t *t);
/* Restores the console, closes the sockets (also called through atexit once opened). */
void ht_close(host_term_t *t);

#endif
