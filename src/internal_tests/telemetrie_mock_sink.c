// SPDX-License-Identifier: AGPL-3.0-only
/* telemetrie_mock_sink.c — implementation du faux collecteur OTLP loopback.
 *
 * Code socket factorise depuis telemetrie_export_test.c, reduit au
 * chemin direct en clair (ni TLS, ni proxy, ni pair muet). Reste 100 % C :
 * aucune allocation OWL, aucun acces a la VM. */

#include "telemetrie_mock_sink.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef SOCKET ms_socket_t;
  #define MS_INVALID   INVALID_SOCKET
  #define MS_CLOSE     closesocket
  #define MS_SHUT_WR   SD_SEND
  #define MS_SLEEP(ms) Sleep((DWORD)(ms))
  #define ms_strncasecmp _strnicmp
#else
  #include <pthread.h>
  #include <sys/socket.h>
  #include <sys/select.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <strings.h>
  #include <time.h>
  typedef int ms_socket_t;
  #define MS_INVALID   (-1)
  #define MS_CLOSE     close
  #define MS_SHUT_WR   SHUT_WR
  #define ms_strncasecmp strncasecmp
  static void ms_sleep_ms(int ms) {
      struct timespec ts; ts.tv_sec = ms / 1000;
      ts.tv_nsec = (long)(ms % 1000) * 1000000L; nanosleep(&ts, NULL);
  }
  #define MS_SLEEP(ms) ms_sleep_ms((int)(ms))
#endif

/* Lie un socket loopback sur un port ephemere et attend UNE connexion (5 s
 * max). Renseigne m->port des que l'ecoute est etablie. */
static ms_socket_t ms_accept_one(TeleMockSink* m) {
    ms_socket_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == MS_INVALID) return MS_INVALID;
    int un = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&un, sizeof(un));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((unsigned short)m->port_demande_);  /* 0 -> ephemere */
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) { MS_CLOSE(srv); return MS_INVALID; }
    socklen_t alen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &alen) != 0 || listen(srv, 1) != 0) {
        MS_CLOSE(srv); return MS_INVALID;
    }
    m->port = ntohs(addr.sin_port);
    fd_set rd; FD_ZERO(&rd); FD_SET(srv, &rd);
    struct timeval tv; tv.tv_sec = m->timeout_s_ > 0 ? m->timeout_s_ : 5; tv.tv_usec = 0;
    ms_socket_t cli = MS_INVALID;
    if (select((int)srv + 1, &rd, NULL, NULL, &tv) > 0) cli = accept(srv, NULL, NULL);
    MS_CLOSE(srv);
    return cli;
}

/* Lit les entetes jusqu'au CRLFCRLF, puis le corps selon Content-Length,
 * capture les deux dans m, et repond 200. */
static void ms_sert(TeleMockSink* m, ms_socket_t cli) {
    char buf[TELE_MOCK_CAP + 1];
    size_t len = 0;
    size_t hdr_end = 0;
    while (len < TELE_MOCK_CAP) {
        int fini = 0;
        for (size_t i = 3; i < len; i++)
            if (buf[i-3]=='\r'&&buf[i-2]=='\n'&&buf[i-1]=='\r'&&buf[i]=='\n') { hdr_end = i + 1; fini = 1; break; }
        if (fini) break;
        int n = recv(cli, buf + len, (int)(TELE_MOCK_CAP - len), 0);
        if (n <= 0) break;
        len += (size_t)n;
    }
    buf[len] = '\0';
    size_t hl = hdr_end < sizeof(m->requete) ? hdr_end : sizeof(m->requete) - 1;
    memcpy(m->requete, buf, hl);
    m->requete[hl] = '\0';

    size_t clen = 0;
    for (size_t i = 0; i + 15 < len; i++) {
        if (ms_strncasecmp(buf + i, "Content-Length:", 15) == 0) {
            clen = (size_t)atoi(buf + i + 15);
            break;
        }
    }
    size_t deja = len - hdr_end;
    m->corps_len = 0;
    if (deja > 0 && clen > 0) {
        size_t n = deja < clen ? deja : clen;
        memcpy(m->corps, buf + hdr_end, n);
        m->corps_len = n;
    }
    while (m->corps_len < clen && m->corps_len < TELE_MOCK_CAP) {
        int n = recv(cli, m->corps + m->corps_len, (int)(clen - m->corps_len), 0);
        if (n <= 0) break;
        m->corps_len += (size_t)n;
    }
    m->corps[m->corps_len] = '\0';

    const char* rep = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
    send(cli, rep, (int)strlen(rep), 0);
    shutdown(cli, MS_SHUT_WR);
    char poub[256];
    int garde = 0;
    while (garde++ < 32) { int n = recv(cli, poub, sizeof(poub), 0); if (n <= 0) break; }
    MS_CLOSE(cli);
}

#ifdef _WIN32
static DWORD WINAPI ms_thread_fn(LPVOID arg) {
#else
static void* ms_thread_fn(void* arg) {
#endif
    TeleMockSink* m = (TeleMockSink*)arg;
    ms_socket_t cli = ms_accept_one(m);
    if (cli != MS_INVALID) ms_sert(m, cli);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

int tele_mock_sink_demarre(TeleMockSink* m) {
    return tele_mock_sink_demarre_ex(m, 0, 0);
}

int tele_mock_sink_demarre_ex(TeleMockSink* m, int port, int timeout_s) {
    memset(m, 0, sizeof(*m));
    m->port_demande_ = port;
    m->timeout_s_    = timeout_s;
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 0, ms_thread_fn, m, 0, NULL);
    if (!h) return 0;
    m->thread_ = (void*)h;
#else
    pthread_t* t = (pthread_t*)malloc(sizeof(pthread_t));
    if (!t) return 0;
    if (pthread_create(t, NULL, ms_thread_fn, m) != 0) { free(t); return 0; }
    m->thread_ = (void*)t;
#endif
    m->demarre_ = 1;
    int attendu = 0;
    while (m->port == 0 && attendu < 2000) { MS_SLEEP(10); attendu += 10; }
    return m->port > 0;
}

void tele_mock_sink_joint(TeleMockSink* m) {
    if (!m->demarre_) return;
#ifdef _WIN32
    WaitForSingleObject((HANDLE)m->thread_, 15000);
    CloseHandle((HANDLE)m->thread_);
#else
    pthread_join(*(pthread_t*)m->thread_, NULL);
    free(m->thread_);
#endif
    m->thread_ = NULL;
    m->demarre_ = 0;
}
