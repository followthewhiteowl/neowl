// SPDX-License-Identifier: AGPL-3.0-only
/* http_timeout_split_test.c — 
 *
 * Verrou du SPLIT des deux timeouts du client HTTP : la connexion
 * (TimeoutConnexion) et l'attente de reponse (DuréeNonRéponse) sont desormais
 * bornees DISTINCTEMENT. Avant ce fix, `fn_http_envoie` fusionnait les deux en
 * `max(TimeoutConnexion, DuréeNonRéponse)` sur un unique timeout socket, et le
 * connect etait bloquant (timeout OS, jamais TimeoutConnexion). Ces deux
 * defauts sont invisibles depuis l'OWL (pas d'horloge, pas de mock de latence),
 * d'ou ce test C deterministe et rapide.
 *
 * `connect_tcp` et le chemin recv sont static dans stdlib_http.c : trois hooks
 * (owl_http_connect_tcp_for_test / _recv_for_test / _close_for_test) les
 * exposent sans dependre de la VM.
 *
 * Trois vecteurs, tous sur sockets loopback (ou blackhole RFC 5737), timeouts
 * courts :
 *
 *   T1 — RECV borne par DuréeNonRéponse, PAS par TimeoutConnexion.
 *        Serveur qui accepte puis se tait. Client : connect=3000 ms (grand),
 *        io=300 ms (petit). Le recv rend une erreur a ~300 ms, pas a ~3000 ms.
 *        C'est le verrou direct de la non-fusion cote reponse : l'ancien
 *        max(3000,300)=3000 aurait fait patienter le recv bien plus longtemps.
 *
 *   T2 — NON-FUSION inverse : le petit TimeoutConnexion ne coupe PAS l'attente
 *        de reponse. Serveur qui envoie apres ~600 ms. Client : connect=200 ms
 *        (petit), io=5000 ms (grand). Le recv aboutit (donnee recue a ~600 ms),
 *        preuve que l'attente de reponse N'EST PAS bornee par TimeoutConnexion.
 *
 *   T3 — CONNECT reellement a timeout. Connexion vers un hote non routable
 *        (192.0.2.1, TEST-NET-1) avec connect=400 ms : echoue en temps borne,
 *        jamais au defaut OS (~21 s). L'ancien connect bloquant aurait pendu.
 *
 * Execute via `owl --self-test-net` (cf. main.c).
 * ================================================================== */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef HANDLE ts_thread_t;
#else
  #include <pthread.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <time.h>
  typedef pthread_t ts_thread_t;
#endif

/* Hooks exposes par stdlib_http.c (connect_tcp + recv sont static). */
extern intptr_t owl_http_connect_tcp_for_test(const char* host, int port,
                                              int connect_ms, int io_ms);
extern int      owl_http_recv_for_test(intptr_t sock, char* buf, int cap);
extern void     owl_http_close_for_test(intptr_t sock);

static int g_pass = 0;
static int g_fail = 0;

#define TS_CHECK(expr, label) do { \
    if (expr) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "  FAIL: %s (line %d)\n", label, __LINE__); } \
} while (0)

/* Horloge monotone en millisecondes. */
static uint64_t ts_now_ms(void) {
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)(t.tv_nsec / 1000000);
#endif
}

static void ts_sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

/* ================================================================
 * Mini-serveur loopback : accepte UNE connexion puis, selon le mode,
 * se tait (STALL) ou envoie "PONG" apres un delai (DELAY_SEND).
 * ================================================================ */

enum { TS_MODE_STALL = 0, TS_MODE_DELAY_SEND = 1 };

typedef struct {
    int port;       /* OUT : port assigne par l'OS */
    int ready;      /* OUT : 1 quand listen() a reussi */
    int mode;       /* IN  : TS_MODE_* */
    int delay_ms;   /* IN  : DELAY_SEND — delai avant l'envoi */
    int hold_ms;    /* IN  : STALL — duree de maintien avant close */
} TSrvCtx;

#ifdef _WIN32
static DWORD WINAPI ts_server_thread(LPVOID arg) {
#else
static void* ts_server_thread(void* arg) {
#endif
    TSrvCtx* ctx = (TSrvCtx*)arg;
    ctx->ready = 0;

#ifdef _WIN32
    SOCKET srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCKET) return 0;
#else
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return NULL;
#endif
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons(0);

#ifdef _WIN32
    #define TS_SRV_BAIL() do { closesocket(srv); return 0; } while (0)
#else
    #define TS_SRV_BAIL() do { close(srv); return NULL; } while (0)
#endif

    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) TS_SRV_BAIL();
    socklen_t alen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &alen) != 0) TS_SRV_BAIL();
    ctx->port = ntohs(addr.sin_port);
    if (listen(srv, 1) != 0) TS_SRV_BAIL();
    ctx->ready = 1;

#ifdef _WIN32
    SOCKET cli = accept(srv, NULL, NULL);
    closesocket(srv);
    if (cli == INVALID_SOCKET) return 0;
#else
    int cli = accept(srv, NULL, NULL);
    close(srv);
    if (cli < 0) return NULL;
#endif

    if (ctx->mode == TS_MODE_DELAY_SEND) {
        ts_sleep_ms(ctx->delay_ms);
        send(cli, "PONG", 4, 0);
    } else {
        /* STALL : rien envoye, on maintient la connexion ouverte assez
         * longtemps pour que le recv client expire AVANT un close serveur. */
        ts_sleep_ms(ctx->hold_ms);
    }

#ifdef _WIN32
    shutdown(cli, SD_BOTH); closesocket(cli);
    return 0;
#else
    shutdown(cli, SHUT_RDWR); close(cli);
    return NULL;
#endif
}

static int ts_spawn(ts_thread_t* th, TSrvCtx* ctx) {
#ifdef _WIN32
    *th = CreateThread(NULL, 0, ts_server_thread, ctx, 0, NULL);
    return (*th != NULL) ? 0 : -1;
#else
    return pthread_create(th, NULL, ts_server_thread, ctx);
#endif
}

static void ts_join(ts_thread_t th) {
#ifdef _WIN32
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
#else
    pthread_join(th, NULL);
#endif
}

static int ts_wait_ready(TSrvCtx* ctx, int timeout_ms) {
    int waited = 0;
    while (ctx->ready == 0 && waited < timeout_ms) {
        ts_sleep_ms(10);
        waited += 10;
    }
    return ctx->ready;
}

/* ================================================================
 * Vecteurs
 * ================================================================ */

/* T1 — recv borne par DuréeNonRéponse (petit io), PAS par TimeoutConnexion
 * (grand connect). Verrou direct de la non-fusion cote reponse. */
static void ts_test_recv_borne_par_duree_non_reponse(void) {
    TSrvCtx ctx; memset(&ctx, 0, sizeof(ctx));
    ctx.mode = TS_MODE_STALL; ctx.hold_ms = 1200;
    ts_thread_t th;
    if (ts_spawn(&th, &ctx) != 0) { TS_CHECK(0, "spawn serveur T1"); return; }
    if (!ts_wait_ready(&ctx, 2000)) { TS_CHECK(0, "serveur T1 pret"); ts_join(th); return; }

    intptr_t fd = owl_http_connect_tcp_for_test("127.0.0.1", ctx.port, 3000, 300);
    TS_CHECK(fd != (intptr_t)-1, "T1 connect loopback OK");
    if (fd != (intptr_t)-1) {
        char buf[64];
        uint64_t t0 = ts_now_ms();
        int n = owl_http_recv_for_test(fd, buf, (int)sizeof buf);
        uint64_t el = ts_now_ms() - t0;
        TS_CHECK(n <= 0, "T1 recv expire (aucune donnee), rend <= 0");
        TS_CHECK(el >= 150, "T1 recv a bien patiente (>=150ms), pas une erreur instantanee");
        TS_CHECK(el < 1500, "T1 recv borne par DuréeNonRéponse=300ms, PAS par TimeoutConnexion=3000ms");
        owl_http_close_for_test(fd);
    }
    ts_join(th);
}

/* T2 — non-fusion inverse : petit TimeoutConnexion, grand DuréeNonRéponse,
 * serveur lent. L'attente de reponse N'EST PAS coupee par TimeoutConnexion. */
static void ts_test_reponse_non_coupee_par_connect(void) {
    TSrvCtx ctx; memset(&ctx, 0, sizeof(ctx));
    ctx.mode = TS_MODE_DELAY_SEND; ctx.delay_ms = 600;
    ts_thread_t th;
    if (ts_spawn(&th, &ctx) != 0) { TS_CHECK(0, "spawn serveur T2"); return; }
    if (!ts_wait_ready(&ctx, 2000)) { TS_CHECK(0, "serveur T2 pret"); ts_join(th); return; }

    intptr_t fd = owl_http_connect_tcp_for_test("127.0.0.1", ctx.port, 200, 5000);
    TS_CHECK(fd != (intptr_t)-1, "T2 connect loopback OK (petit TimeoutConnexion)");
    if (fd != (intptr_t)-1) {
        char buf[64]; memset(buf, 0, sizeof buf);
        uint64_t t0 = ts_now_ms();
        int n = owl_http_recv_for_test(fd, buf, (int)sizeof buf);
        uint64_t el = ts_now_ms() - t0;
        TS_CHECK(n > 0, "T2 recv recoit la donnee differee (attente non coupee par connect=200ms)");
        TS_CHECK(el >= 400, "T2 recv a patiente jusqu'au delai serveur (~600ms), au-dela du connect");
        owl_http_close_for_test(fd);
    }
    ts_join(th);
}

/* T3 — connect reellement a timeout : hote non routable, echec en temps borne
 * (jamais le defaut OS ~21s de l'ancien connect bloquant). */
static void ts_test_connect_timeout_reel(void) {
    uint64_t t0 = ts_now_ms();
    intptr_t fd = owl_http_connect_tcp_for_test("192.0.2.1", 80, 400, 5000);
    uint64_t el = ts_now_ms() - t0;
    TS_CHECK(fd == (intptr_t)-1, "T3 connect vers hote non routable echoue");
    if (fd != (intptr_t)-1) owl_http_close_for_test(fd);
    TS_CHECK(el < 5000, "T3 connect borne par TimeoutConnexion, pas le defaut OS (~21s)");
}

int http_timeout_split_self_test_run(void) {
#ifdef _WIN32
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
#endif
    g_pass = 0; g_fail = 0;

    ts_test_recv_borne_par_duree_non_reponse();
    ts_test_reponse_non_coupee_par_connect();
    ts_test_connect_timeout_reel();

    fprintf(stderr, "http_timeout_split: %d passed, %d failed\n", g_pass, g_fail);
#ifdef _WIN32
    WSACleanup();
#endif
    return g_fail;
}
