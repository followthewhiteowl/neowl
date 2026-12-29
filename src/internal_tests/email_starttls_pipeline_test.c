// SPDX-License-Identifier: AGPL-3.0-only
/* email_starttls_pipeline_test.c —  (audit sécurité #4, finding F4).
 *
 * STARTTLS plaintext-command-injection / buffering (CWE-345 / CWE-74, classe
 * CVE-2011-0411). Le client SMTP lit le "220" de STARTTLS puis bascule en TLS.
 * `smtp_read_line` ne `recv` que lorsque son buffer applicatif est vide et
 * bufferise tout ce qui suit le \n du même segment TCP. Des octets qu'un MITM
 * colle après "220\r\n", avant le handshake, restaient dans rbuf et étaient
 * relus par le EHLO post-STARTTLS comme s'ils venaient du canal chiffré.
 *
 * On ne peut pas mener un vrai handshake TLS contre un mock en clair : le
 * symptôme « octets pré-TLS relus post-TLS » exige un tunnel TLS établi,
 * impossible ici. L'angle testable est en AMONT du handshake : un serveur
 * honnête n'émet rien après le "220" STARTTLS avant le ClientHello. Le fix
 * détecte des octets déjà bufferisés à cet instant (rpos < rlen) et avorte la
 * session AVANT `owl_tls_start_tls`. Observable côté serveur : le client
 * n'entame PAS le handshake (aucun ClientHello n'arrive) quand des octets sont
 * pipelinés ; il l'entame normalement sur une séquence STARTTLS propre.
 *
 * Mini-serveur SMTP maison (calque sur email_injection_crlf_smtp_test.c :
 * sockets OS directs, orthogonal au client sous test). Le vrai client
 * (EmailOuvreSession, jamais mocké) pilote la conversation jusqu'au STARTTLS.
 *
 * Exécuté via `owl --self-test-net`. Gère son propre vm_init/vm_free. */

#include "../vm.h"
#include "../object.h"
#include "../table.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef HANDLE estp_thread_t;
#else
  #include <pthread.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <sys/time.h>
  #include <unistd.h>
  typedef pthread_t estp_thread_t;
#endif

static int g_pass = 0;
static int g_fail = 0;

static void compte(int ok, const char* label, int ligne) {
    if (ok) g_pass++;
    else { g_fail++; fprintf(stderr, "  FAIL EMAIL-STARTTLS-PIPE [%s] (ligne %d)\n", label, ligne); }
}
#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* ================================================================
 * Mini-serveur SMTP : accueil -> EHLO -> STARTTLS. Après le "220" STARTTLS
 * (éventuellement suivi d'octets pipelinés dans le même segment), observe si
 * le client envoie quoi que ce soit (ClientHello = début du handshake) avant
 * de fermer. `pipeline` arme l'injection d'octets post-220 pré-TLS.
 * ================================================================ */

typedef struct {
    int  port;
    int  ready;
    int  pipeline;            /* 1 : pipeline des octets après le 220 STARTTLS */
    int  saw_starttls;        /* le serveur a bien reçu la commande STARTTLS */
    int  post_starttls_bytes; /* octets reçus après le 220 STARTTLS (ClientHello) */
} StpMockCtx;

#ifdef _WIN32
typedef SOCKET estp_sock_t;
#define ESTP_INVALID INVALID_SOCKET
#else
typedef int estp_sock_t;
#define ESTP_INVALID (-1)
#endif

static void estp_close(estp_sock_t s) {
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

static void estp_set_rcv_timeout(estp_sock_t s, int ms) {
#ifdef _WIN32
    DWORD tv = (DWORD)ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
#else
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

/* Lit une ligne terminée par '\n' (strip du '\r' final). -1 sur EOF/erreur. */
static int estp_read_line(estp_sock_t fd, char* out, int cap) {
    int n = 0;
    for (;;) {
        char c;
        int r = recv(fd, &c, 1, 0);
        if (r <= 0) return (n > 0) ? n : -1;
        if (c == '\n') break;
        if (n < cap - 1) out[n++] = c;
    }
    out[n] = '\0';
    if (n > 0 && out[n - 1] == '\r') { out[--n] = '\0'; }
    return n;
}

static int estp_starts_with_ci(const char* s, const char* prefix) {
#ifdef _WIN32
    return _strnicmp(s, prefix, strlen(prefix)) == 0;
#else
    return strncasecmp(s, prefix, strlen(prefix)) == 0;
#endif
}

#ifdef _WIN32
static DWORD WINAPI stp_mock_thread(LPVOID arg) {
#else
static void* stp_mock_thread(void* arg) {
#endif
    StpMockCtx* ctx = (StpMockCtx*)arg;
    ctx->ready = 0;

    estp_sock_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == ESTP_INVALID) return 0;
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));

    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons(0);
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) { estp_close(srv); return 0; }

    socklen_t addrLen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &addrLen) != 0) { estp_close(srv); return 0; }
    ctx->port = ntohs(addr.sin_port);

    if (listen(srv, 1) != 0) { estp_close(srv); return 0; }
    ctx->ready = 1;

    estp_sock_t cli = accept(srv, NULL, NULL);
    estp_close(srv);
    if (cli == ESTP_INVALID) return 0;

    /* Bannière d'accueil. */
    static const char GREETING[] = "220 mock.owl.test ready\r\n";
    send(cli, GREETING, (int)(sizeof(GREETING) - 1), 0);

    char line[2048];
    /* EHLO initial (le client en attend un 250 avant de tenter STARTTLS). */
    if (estp_read_line(cli, line, (int)sizeof(line)) < 0) { estp_close(cli); return 0; }
    static const char EHLO_RESP[] = "250-mock.owl.test\r\n250 STARTTLS\r\n";
    send(cli, EHLO_RESP, (int)(sizeof(EHLO_RESP) - 1), 0);

    /* STARTTLS. */
    if (estp_read_line(cli, line, (int)sizeof(line)) < 0) { estp_close(cli); return 0; }
    if (estp_starts_with_ci(line, "STARTTLS")) ctx->saw_starttls = 1;

    if (ctx->pipeline) {
        /* "220" + octets pipelinés AVANT le handshake, dans le MÊME segment.
         * Un client correct doit les refuser comme violation de protocole. */
        static const char R[] =
            "220 ready to start TLS\r\n250 injected-by-mitm\r\n";
        send(cli, R, (int)(sizeof(R) - 1), 0);
    } else {
        static const char R[] = "220 ready to start TLS\r\n";
        send(cli, R, (int)(sizeof(R) - 1), 0);
    }

    /* Observe ce que le client fait ensuite : s'il entame le handshake TLS il
     * envoie un ClientHello (recv > 0) ; s'il avorte, il ferme (recv == 0).
     * Timeout de garde contre tout blocage improbable. */
    estp_set_rcv_timeout(cli, 3000);
    char tmp[512];
    int r = recv(cli, tmp, (int)sizeof(tmp), 0);
    ctx->post_starttls_bytes = (r > 0) ? r : 0;

    estp_close(cli);
    return 0;
}

static int spawn(estp_thread_t* th, StpMockCtx* ctx) {
#ifdef _WIN32
    *th = CreateThread(NULL, 0, stp_mock_thread, ctx, 0, NULL);
    return (*th != NULL) ? 0 : -1;
#else
    return pthread_create(th, NULL, stp_mock_thread, ctx);
#endif
}

static void join(estp_thread_t th) {
#ifdef _WIN32
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
#else
    pthread_join(th, NULL);
#endif
}

static int wait_ready(StpMockCtx* ctx, int timeout_ms) {
    int waited = 0;
    while (ctx->ready == 0 && waited < timeout_ms) {
#ifdef _WIN32
        Sleep(10);
#else
        struct timespec ts = { 0, 10 * 1000 * 1000 }; nanosleep(&ts, NULL);
#endif
        waited += 10;
    }
    return ctx->ready;
}

/* Lance une tentative EmailOuvreSession en STARTTLS vers le mock. */
static void ouvre_session_starttls(int port) {
    char src[768];
    snprintf(src, sizeof(src),
        "gSess est un emailSessionSMTP\n"
        "gSess..AdresseServeur = \"127.0.0.1\"\n"
        "gSess..Port = %d\n"
        "gSess..Option = emailOptionSecureTLS\n"
        "gOuvert est un booleen = EmailOuvreSession(gSess)\n"
        "SI gOuvert ALORS\n"
        "    EmailFermeSession(gSess)\n"
        "FIN\n",
        port);
    InterpretResult ir = vm_interpret(src);
    CHECK(ir == INTERPRET_OK, "harnais_compile_execute");
}

/* ================================================================
 * Cas pipeline — octets pré-TLS injectés après le 220 STARTTLS. Le client
 * doit refuser d'entamer le handshake (abort). ROUGE avant le fix : le client
 * ignore le buffer périmé et envoie son ClientHello.
 * ================================================================ */
static void cas_pipeline_pre_tls_abort(void) {
    vm_init();

    StpMockCtx ctx; memset(&ctx, 0, sizeof(ctx));
    ctx.pipeline = 1;
    estp_thread_t th;
    CHECK(spawn(&th, &ctx) == 0, "P_thread_demarre");
    CHECK(wait_ready(&ctx, 2000), "P_serveur_pret");
    int port = ctx.port;

    ouvre_session_starttls(port);
    join(th);

    CHECK(ctx.saw_starttls == 1, "P_serveur_a_recu_la_commande_starttls");
    /* Cœur du contrat F4 : des octets pipelinés avant le handshake neutralisent
     * la bascule TLS -> AUCUN ClientHello ne doit partir. ROUGE tant que le
     * buffer périmé n'est pas détecté : le client entame le handshake. */
    CHECK(ctx.post_starttls_bytes == 0,
          "P_aucun_octet_post_starttls_le_client_avorte_sur_pipelining_pre_tls");

    vm_free();
}

/* ================================================================
 * Témoin — STARTTLS propre (220 seul). Le client doit entamer le handshake
 * (ClientHello envoyé). Vert avant ET après le fix : la détection de
 * pipelining ne doit pas sur-avorter une session légitime.
 * ================================================================ */
static void cas_temoin_starttls_propre(void) {
    vm_init();

    StpMockCtx ctx; memset(&ctx, 0, sizeof(ctx));
    ctx.pipeline = 0;
    estp_thread_t th;
    CHECK(spawn(&th, &ctx) == 0, "T_thread_demarre");
    CHECK(wait_ready(&ctx, 2000), "T_serveur_pret");
    int port = ctx.port;

    ouvre_session_starttls(port);
    join(th);

    CHECK(ctx.saw_starttls == 1, "T_serveur_a_recu_la_commande_starttls");
    /* Séquence propre : le client doit atteindre et entamer le handshake TLS.
     * Le ClientHello est émis (recv > 0) même si le handshake échoue ensuite
     * faute de pair TLS réel côté mock. */
    CHECK(ctx.post_starttls_bytes > 0,
          "T_client_entame_le_handshake_sur_starttls_propre");

    vm_free();
}

int email_starttls_pipeline_self_test_run(void) {
    printf("== STARTTLS buffer pré-TLS non purgé (fix/2871 F4) ==\n");

    cas_pipeline_pre_tls_abort();
    printf("   pipelining pré-TLS -> abort (aucun ClientHello) : %d/%d\n",
           g_pass, g_pass + g_fail);

    cas_temoin_starttls_propre();
    printf("   témoin STARTTLS propre (handshake entamé) : %d/%d\n",
           g_pass, g_pass + g_fail);

    printf("STARTTLS buffer pré-TLS: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
