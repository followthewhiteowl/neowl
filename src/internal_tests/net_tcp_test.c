// SPDX-License-Identifier: AGPL-3.0-only
/* Self-test du socket TCP.
 *
 * Exécuté via `owl --self-test-net` (cf main.c). Couvre :
 *   - init / shutdown globaux (idempotents)
 *   - Connexion à un port libre → échec propre avec last_error rempli
 *   - Loopback complet : mini-serveur dans un thread, client se
 *     connecte, échange un message, vérifie round-trip
 *
 * Le mini-serveur utilise les API socket OS directement (pas
 * net_tcp.h — pour rester orthogonal et pouvoir tester independamment
 * la couche client). */

#include "net_tcp.h"
#include "net_tcp_server.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef HANDLE tcp_thread_t;
#else
  #include <pthread.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  typedef pthread_t tcp_thread_t;
#endif

static int g_pass = 0;
static int g_fail = 0;

#define TCP_CHECK(expr, label) do { \
    if (expr) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "  FAIL: %s (line %d)\n", label, __LINE__); } \
} while (0)

/* ================================================================
 * Mini-serveur loopback dans un thread.
 *
 * Écoute sur 127.0.0.1:port (port assigné dynamiquement par l'OS via
 * bind sur 0). Reçoit "PING" (4 bytes), répond "PONG\n" (5 bytes),
 * ferme. Un seul accept, donc le thread se termine après une
 * connexion.
 * ================================================================ */

typedef struct {
    int    port;             /* OUT : port assigné par l'OS */
    int    ready;            /* OUT : 1 quand listen() a réussi */
    char   last_request[16]; /* OUT : ce que le serveur a reçu */
} ServerCtx;

#ifdef _WIN32
static DWORD WINAPI server_thread(LPVOID arg) {
#else
static void* server_thread(void* arg) {
#endif
    ServerCtx* ctx = (ServerCtx*)arg;
    ctx->ready = 0;
    ctx->last_request[0] = '\0';

#ifdef _WIN32
    SOCKET srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCKET) return 0;
#else
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return NULL;
#endif

    /* Reuse address pour éviter les TIME_WAIT entre runs. */
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));

    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons(0);  /* OS assigne */

    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
#ifdef _WIN32
        closesocket(srv); return 0;
#else
        close(srv); return NULL;
#endif
    }

    /* Récupère le port assigné. */
    socklen_t addrLen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &addrLen) != 0) {
#ifdef _WIN32
        closesocket(srv); return 0;
#else
        close(srv); return NULL;
#endif
    }
    ctx->port = ntohs(addr.sin_port);

    if (listen(srv, 1) != 0) {
#ifdef _WIN32
        closesocket(srv); return 0;
#else
        close(srv); return NULL;
#endif
    }
    ctx->ready = 1;

    /* Accept une connexion (blocant). */
#ifdef _WIN32
    SOCKET cli = accept(srv, NULL, NULL);
    closesocket(srv);
    if (cli == INVALID_SOCKET) return 0;
#else
    int cli = accept(srv, NULL, NULL);
    close(srv);
    if (cli < 0) return NULL;
#endif

    /* Lit jusqu'a 4 bytes. */
    char buf[16] = {0};
    int n = recv(cli, buf, 4, 0);
    if (n > 0) {
        size_t cap = sizeof(ctx->last_request) - 1;
        size_t cp = (size_t)n < cap ? (size_t)n : cap;
        memcpy(ctx->last_request, buf, cp);
        ctx->last_request[cp] = '\0';
    }

    /* Reponse. */
    send(cli, "PONG\n", 5, 0);

#ifdef _WIN32
    shutdown(cli, SD_BOTH); closesocket(cli);
    return 0;
#else
    shutdown(cli, SHUT_RDWR); close(cli);
    return NULL;
#endif
}

static int spawn_server(tcp_thread_t* th, ServerCtx* ctx) {
#ifdef _WIN32
    *th = CreateThread(NULL, 0, server_thread, ctx, 0, NULL);
    return (*th != NULL) ? 0 : -1;
#else
    return pthread_create(th, NULL, server_thread, ctx);
#endif
}

static void join_server(tcp_thread_t th) {
#ifdef _WIN32
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
#else
    pthread_join(th, NULL);
#endif
}

/* Attend jusqu'a ce que ctx->ready == 1 (avec timeout 2s). */
static int wait_server_ready(ServerCtx* ctx, int timeout_ms) {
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

/* ================================================================
 * Tests
 * ================================================================ */

static void test_global_init(void) {
    TCP_CHECK(owl_tcp_global_init(), "global_init OK");
    /* Idempotent : 2 init successifs doivent marcher. */
    TCP_CHECK(owl_tcp_global_init(), "global_init idempotent");
    owl_tcp_global_shutdown();
    /* Apres 1 shutdown, init compte > 0 donc winsock encore actif. */
    OwlTcpSocket s;
    owl_tcp_init(&s);
    /* test triviale : init structure */
    TCP_CHECK(s.fd == OWL_INVALID_SOCKET, "owl_tcp_init met fd a INVALID");
    TCP_CHECK(s.connected == false, "owl_tcp_init met connected a false");
    owl_tcp_global_shutdown();
}

static void test_connect_refused(void) {
    /* On ne peut pas garantir qu'un port soit fermé… mais 1 est privilégié
     * et l'OS refusera la connexion d'un client non-root. */
    TCP_CHECK(owl_tcp_global_init(), "global_init pre test_connect_refused");

    OwlTcpSocket s;
    owl_tcp_init(&s);
    /* Port 1 sur localhost : pas un service standard, devrait refuser. */
    bool ok = owl_tcp_connect(&s, "127.0.0.1", 1, 1000);
    TCP_CHECK(!ok, "connect a 127.0.0.1:1 echoue (port ferme)");
    TCP_CHECK(s.last_error[0] != '\0', "last_error est rempli sur echec");
    owl_tcp_close(&s);
    owl_tcp_global_shutdown();
}

static void test_loopback(void) {
    TCP_CHECK(owl_tcp_global_init(), "global_init pre test_loopback");

    ServerCtx ctx = {0, 0, {0}};
    tcp_thread_t th;
    int rc = spawn_server(&th, &ctx);
    TCP_CHECK(rc == 0, "spawn server thread");
    if (rc != 0) { owl_tcp_global_shutdown(); return; }

    TCP_CHECK(wait_server_ready(&ctx, 2000), "server ready in 2s");
    if (!ctx.ready) {
        join_server(th);
        owl_tcp_global_shutdown();
        return;
    }

    /* Client : connect au port assigne. */
    OwlTcpSocket s;
    owl_tcp_init(&s);
    bool connected = owl_tcp_connect(&s, "127.0.0.1", ctx.port, 2000);
    TCP_CHECK(connected, "client connect au server loopback");
    if (!connected) {
        join_server(th);
        owl_tcp_global_shutdown();
        return;
    }

    /* Envoie "PING". */
    int sent = owl_tcp_send(&s, "PING", 4);
    TCP_CHECK(sent == 4, "send 4 bytes");

    /* Recoit "PONG\n". */
    char buf[16] = {0};
    bool got = owl_tcp_recv_exact(&s, buf, 5);
    TCP_CHECK(got, "recv_exact 5 bytes");
    TCP_CHECK(memcmp(buf, "PONG\n", 5) == 0, "round-trip PING/PONG");

    owl_tcp_close(&s);
    join_server(th);

    /* Verifie que le serveur a bien recu "PING". */
    TCP_CHECK(strcmp(ctx.last_request, "PING") == 0, "server a recu PING");

    owl_tcp_global_shutdown();
}

/* ================================================================
 * Regression SIGPIPE/EPIPE.
 *
 * Un write() sur une socket dont le pair a disparu leve SIGPIPE sous
 * POSIX. Sans ignore global (owl_install_interrupt_handler, branche
 * POSIX), le process entier MEURT (rc 141 = 128+SIGPIPE) des la premiere
 * ecriture sur pipe casse. Avec l'ignore, send() renvoie -1/EPIPE et la
 * couche net doit le traiter comme une fin de connexion propre.
 *
 * Ce test force un RST (SO_LINGER a 0 cote serveur avant close) puis
 * ecrit en boucle : il PROUVE deux choses d'un coup :
 *   1. le process SURVIT a l'ecriture sur pipe casse (sans l'ignore, il
 *      serait tue avant meme d'imprimer le bilan de la famille) ;
 *   2. owl_tcp_send rend une erreur propre (pas de boucle, pas de hang).
 *
 * Windows n'a pas SIGPIPE : send rend WSAECONNRESET, meme issue (erreur
 * propre), donc le test reste vert sans changer de comportement. */

typedef struct {
    int port;
    int ready;
} ResetCtx;

#ifdef _WIN32
static DWORD WINAPI reset_server_thread(LPVOID arg) {
#else
static void* reset_server_thread(void* arg) {
#endif
    ResetCtx* ctx = (ResetCtx*)arg;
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

    struct sockaddr_in addr = {0};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons(0);
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) goto ferme_srv;

    socklen_t addrLen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &addrLen) != 0) goto ferme_srv;
    ctx->port = ntohs(addr.sin_port);
    if (listen(srv, 1) != 0) goto ferme_srv;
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
    /* SO_LINGER timeout 0 -> close() envoie un RST, pas un FIN propre :
     * garantit que la prochaine ecriture du client tombe sur EPIPE/ECONNRESET
     * de maniere deterministe (pas de demi-close qui laisserait le write
     * reussir en buffer). */
    struct linger lg; lg.l_onoff = 1; lg.l_linger = 0;
    setsockopt(cli, SOL_SOCKET, SO_LINGER, (const char*)&lg, sizeof(lg));
#ifdef _WIN32
    closesocket(cli);
    return 0;
#else
    close(cli);
    return NULL;
#endif

ferme_srv:
#ifdef _WIN32
    closesocket(srv);
    return 0;
#else
    close(srv);
    return NULL;
#endif
}

static void test_epipe_broken_peer(void) {
    TCP_CHECK(owl_tcp_global_init(), "global_init pre test_epipe");

    ResetCtx ctx = {0, 0};
    tcp_thread_t th;
#ifdef _WIN32
    th = CreateThread(NULL, 0, reset_server_thread, &ctx, 0, NULL);
    int rc = (th != NULL) ? 0 : -1;
#else
    int rc = pthread_create(&th, NULL, reset_server_thread, &ctx);
#endif
    TCP_CHECK(rc == 0, "spawn reset server thread");
    if (rc != 0) { owl_tcp_global_shutdown(); return; }

    int ready = 0, waited = 0;
    while (!ctx.ready && waited < 2000) {
#ifdef _WIN32
        Sleep(10);
#else
        struct timespec ts = { 0, 10 * 1000 * 1000 }; nanosleep(&ts, NULL);
#endif
        waited += 10;
    }
    ready = ctx.ready;
    TCP_CHECK(ready, "reset server ready in 2s");
    if (!ready) { join_server(th); owl_tcp_global_shutdown(); return; }

    OwlTcpSocket s;
    owl_tcp_init(&s);
    bool connected = owl_tcp_connect(&s, "127.0.0.1", ctx.port, 2000);
    TCP_CHECK(connected, "client connect au reset server");
    if (!connected) { join_server(th); owl_tcp_global_shutdown(); return; }

    /* Le serveur a accepte puis close(RST). Laisse le RST arriver. */
    join_server(th);

    /* Ecrit en boucle sur le pair disparu : sans l'ignore SIGPIPE global,
     * le process serait TUE ici (jamais atteindre les asserts ci-dessous
     * -> self-test net en rc 141). Avec l'ignore, send rend -1 au plus
     * tard au 2e envoi (le 1er peut encore partir en buffer avant le RST). */
    char gros[8192];
    memset(gros, 'X', sizeof(gros));
    int echec_vu = 0;
    for (int i = 0; i < 64 && !echec_vu; i++) {
        int n = owl_tcp_send(&s, gros, sizeof(gros));
        if (n < 0) echec_vu = 1;
    }
    TCP_CHECK(echec_vu, "ecriture sur pair RST rend une erreur (pas de mort SIGPIPE)");
    TCP_CHECK(s.last_error[0] != '\0', "last_error rempli apres EPIPE");

    owl_tcp_close(&s);
    owl_tcp_global_shutdown();
}

/* ================================================================
 * Front reacteur : plafond DUR des connexions tenues avant service.
 *
 * `connexions_max` ne borne que le SERVICE (workers). Le front reacteur
 * accepte et TIENT des connexions non encore servies : en classification
 * (`pending`), en file de dispatch, et garees keep-alive idle. Sans plafond,
 * un flux de connexions ouvertes SANS ligne de requete remplit `pending`
 * jusqu'a l'epuisement fd/tas, la seule purge etant le timer idle. Ces tests
 * prouvent (1) que le flux est borne au plafond derive de connexions_max, et
 * (2) que le service normal (control inline) n'est pas regresse par ce
 * plafond (benefice  : avance d'accept preservee). */

/* Classifieur minimal : une ligne complete (vue un '\n') -> route de controle,
 * servie inline sur le thread reacteur. Rien recu -> INCOMPLET (reste pending :
 * c'est exactement l'etat qu'un flux de connexions muettes fait enfler). */
static int reac_classe_sur_nl(const char* o, size_t n, void* u) {
    (void)u;
    for (size_t i = 0; i < n; i++) if (o[i] == '\n') return OWL_TCPS_CLASSE_CONTROLE;
    return OWL_TCPS_CLASSE_INCOMPLET;
}

/* Service de controle inline : repond "PONG\n" et rend la main. */
static void reac_sert_pong(OwlTcpConn* c, void* u) {
    (void)u;
    owl_tcp_conn_ecrit(c, "PONG\n", 5, 1000);
}

static void reac_dodo_ms(int ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000 * 1000 };
    nanosleep(&ts, NULL);
#endif
}

static OwlTcpPool* reac_pool_demarre(OwlTcpListener* l, int connexions_max) {
    if (!owl_tcp_listener_ouvre(l, "127.0.0.1", 0, 128, false)) return NULL;
    OwlTcpPoolConfig cfg;
    owl_tcp_pool_config_defaut(&cfg);
    cfg.nb_workers             = 1;
    cfg.connexions_max         = connexions_max;
    cfg.reac_classe_timeout_ms = 5000;   /* pending survit a la mesure */
    return owl_tcp_pool_reacteur_demarre(l, &cfg, reac_sert_pong, NULL,
                                         reac_classe_sur_nl, NULL,
                                         NULL, NULL, NULL, NULL, NULL,
                                         NULL, NULL, 0);
}

/* Non-regression debit / famine : des connexions de controle legitimes sont
 * toutes servies, et le front ne tient qu'une poignee de connexions a la fois
 * (bien sous le plafond). Vert avec ou sans l'enforcement — c'est le garde-fou
 * qui prouve que le plafond ne casse pas le service normal. */
static void test_reac_front_debit(void) {
    TCP_CHECK(owl_tcp_global_init(), "global_init pre reac_debit");
    OwlTcpListener l;
    OwlTcpPool* p = reac_pool_demarre(&l, 1);
    TCP_CHECK(p != NULL, "pool reacteur demarre (debit)");
    if (!p) { owl_tcp_global_shutdown(); return; }

    const int N = 8;   /* < plafond (16) : tout doit passer */
    int round_trips = 0;
    for (int i = 0; i < N; i++) {
        OwlTcpSocket s;
        owl_tcp_init(&s);
        if (!owl_tcp_connect(&s, "127.0.0.1", l.port, 2000)) { owl_tcp_close(&s); continue; }
        if (owl_tcp_send(&s, "P\n", 2) == 2) {
            char buf[8] = {0};
            if (owl_tcp_recv_exact(&s, buf, 5) && memcmp(buf, "PONG\n", 5) == 0)
                round_trips++;
        }
        owl_tcp_close(&s);
    }
    TCP_CHECK(round_trips == N, "8 connexions de controle servies (round-trip PONG)");

    /* Attendre que le compteur `servies` rattrape (le dec de service est
     * post-reponse sur le thread reacteur). */
    int waited = 0;
    while (owl_tcp_pool_connexions_servies(p) < (size_t)N && waited < 2000) {
        reac_dodo_ms(20); waited += 20;
    }
    TCP_CHECK(owl_tcp_pool_connexions_servies(p) == (size_t)N, "servies == 8 (aucune perdue)");
    TCP_CHECK(owl_tcp_pool_pic_front_tenues(p) <= owl_tcp_pool_front_tenues_max(p),
              "pic front tenues reste sous le plafond en charge normale");

    owl_tcp_pool_arrete(p);
    owl_tcp_listener_ferme(&l);
    owl_tcp_global_shutdown();
}

/* Securite (F10) : un flux de connexions ouvertes SANS ligne de requete ne doit
 * JAMAIS faire tenir au front plus que son plafond. Sans enforcement, les 48
 * connexions muettes restent toutes dans `pending` (pic == 48 > plafond) : ROUGE
 * attendu avant le correctif. Avec enforcement, le front en tient exactement le
 * plafond et refuse le reste (fermeture immediate, backlog noyau). */
static void test_reac_front_cap(void) {
    TCP_CHECK(owl_tcp_global_init(), "global_init pre reac_cap");
    OwlTcpListener l;
    OwlTcpPool* p = reac_pool_demarre(&l, 1);   /* plafond = 1 * 16 = 16 */
    TCP_CHECK(p != NULL, "pool reacteur demarre (cap)");
    if (!p) { owl_tcp_global_shutdown(); return; }

    size_t cap = owl_tcp_pool_front_tenues_max(p);
    TCP_CHECK(cap == 16, "plafond derive de connexions_max (1 * 16)");

    const int FLOOD = 48;   /* 3x le plafond : sature largement */
    OwlTcpSocket* flot = (OwlTcpSocket*)calloc((size_t)FLOOD, sizeof(OwlTcpSocket));
    int ouverts = 0;
    for (int i = 0; i < FLOOD; i++) {
        owl_tcp_init(&flot[i]);
        if (owl_tcp_connect(&flot[i], "127.0.0.1", l.port, 2000)) ouverts++;
        /* On N'ENVOIE RIEN : la connexion reste en phase pending cote serveur. */
    }
    TCP_CHECK(ouverts == FLOOD, "48 connexions muettes ouvertes");

    /* Laisser le reacteur drainer le backlog (accept par tick de 50 ms). Au
     * repos, `front_tenues` se fige : soit au plafond (enforcement), soit au
     * flot complet (sans). On echantillonne le pic observe. */
    reac_dodo_ms(1500);

    size_t pic = owl_tcp_pool_pic_front_tenues(p);
    TCP_CHECK(pic <= cap, "flood borne : pic front tenues <= plafond");
    TCP_CHECK(pic == cap, "flood borne au plafond exact (accept jusqu'au plafond, refus au-dela)");

    for (int i = 0; i < FLOOD; i++) owl_tcp_close(&flot[i]);
    free(flot);
    owl_tcp_pool_arrete(p);
    owl_tcp_listener_ferme(&l);
    owl_tcp_global_shutdown();
}

int net_tcp_self_test_run(void) {
    g_pass = 0;
    g_fail = 0;

    test_global_init();
    test_connect_refused();
    test_loopback();
    test_epipe_broken_peer();
    test_reac_front_debit();
    test_reac_front_cap();

    printf("net_tcp self-test: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail;
}
