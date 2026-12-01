// SPDX-License-Identifier: AGPL-3.0-only
/* http_reacteur_keepalive_test.c — keep-alive evenementiel (park/resume).
 *
 * Ticket : ...
 * Design :  (park/resume des connexions keep-alive idle sur le reacteur),
 *          amende la consequence keep-alive d'.
 *
 * DIGUE TEST-FIRST. Etat du socle avant le fix : la boucle keep-alive de
 * sert_connexion_impl (http_server.c) bloque le worker sur owl_tcp_conn_lit au
 * creux inter-requetes jusqu'a timeout_inactivite_ms (5000 ms). Un worker est
 * donc colle a chaque connexion keep-alive IDLE. Avec N >= nb_workers connexions
 * tenues ouvertes-idle, les workers sont tous pris et une requete FRAICHE attend
 * ~5 s qu'un worker se libere (famine mesurable, deterministe).
 *
 * Model-free : un handler_rep DIRECT (reponse bufferisee "court-ok", zero VM,
 * zero executeur) sert chaque requete. Le keep-alive de base suffit a reproduire
 * le bug — pas besoin de SSE/flux.
 *
 * FAMILLE 0 — discriminant de famine : N = nb_workers+2 connexions keep-alive
 * tenues IDLE (requete servie puis plus rien envoye) ne doivent PLUS empecher le
 * service prompt d'une requete FRAICHE. ROUGE aujourd'hui (la fraiche attend
 * qu'un worker se libere d'une attente d'inactivite de ~5 s) ; VERT apres le fix
 * (les N idle sont GAREES sur le reacteur, aucun worker retenu, la fraiche est
 * servie en dizaines de ms).
 *
 * FAMILLE 1 — park -> resume (correction) : un pair envoie req1 keep-alive, lit
 * la reponse, ATTEND (connexion garee sur le reacteur), puis envoie req2 sur la
 * MEME socket. req2 doit etre servie correctement (parseur reutilise, jamais
 * re-init entre requetes), et chaque connexion ne compte QU'UNE fois dans
 * connexions_servies (comptage differe au finalize). Client socket manuel a deux
 * phases (lire resp1 PUIS emettre req2 sur le meme socket — ce que le mock ne
 * permet pas), modele http_serve_test.c famille 5.
 *
 * Execute via `owl --self-test-net` (cf. main.c).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../http_server.h"
#include "../http_exec.h"
#include "../net_mock_peer.h"
#include "../net_tcp_server.h"

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  #define KA_SLEEP(ms)  Sleep((DWORD)(ms))
#else
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <time.h>
  #include <pthread.h>
  static void ka_sleep_ms(int ms) {
      struct timespec ts;
      ts.tv_sec  = ms / 1000;
      ts.tv_nsec = (long)(ms % 1000) * 1000L * 1000L;
      nanosleep(&ts, NULL);
  }
  #define KA_SLEEP(ms)  ka_sleep_ms((int)(ms))
#endif

/* ================================================================
 * Comptage
 * ================================================================ */

enum { FAM_FAMINE = 0, FAM_PARK_RESUME, FAM_NB };

static int g_pass[FAM_NB] = {0};
static int g_fail[FAM_NB] = {0};
static int g_famille = FAM_FAMINE;

static void compte(int ok, const char* label, int ligne) {
    int f = (g_famille >= 0 && g_famille < FAM_NB) ? g_famille : 0;
    if (ok) g_pass[f]++;
    else { g_fail[f]++; fprintf(stderr, "  FAIL [%s] (ligne %d)\n", label, ligne); }
}

#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* ================================================================
 * Handler model-free : reponse bufferisee keep-alive-able pour tout chemin.
 * ================================================================ */

static OwlHttpRep* handler_court(const OwlHttpRequete* req, void* user) {
    (void)req; (void)user;
    return owl_http_rep_cree_tampon(200, "text/plain", "court-ok", 8);
}

/* ================================================================
 * Pair keep-alive IDLE (via OwlMockPeer) : emet UN GET keep-alive, lit la
 * reponse, puis GARDE la socket ouverte-idle (ne demi-ferme PAS, sinon le
 * serveur verrait l'EOF entre deux requetes et fermerait). La lecture bloque
 * sur recv jusqu'a timeout_lecture_ms -> c'est la duree de maintien idle.
 * ================================================================ */

typedef struct {
    OwlMockPeer* pair;
    char         requete[128];
} MP;

static void mp_prepare_ka(MP* c, const char* chemin) {
    memset(c, 0, sizeof(*c));
    snprintf(c->requete, sizeof(c->requete),
             "GET %s HTTP/1.1\r\nHost: h\r\nConnection: keep-alive\r\n\r\n", chemin);
}

static void mp_demarre_idle(MP* c, int port, int hold_ms) {
    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                       = OWL_MOCK_ROLE_CONNECTE;
    mc.hote                       = "127.0.0.1";
    mc.port                       = port;
    mc.octets                     = c->requete;
    mc.octets_len                 = strlen(c->requete);
    mc.decoupe                    = OWL_MOCK_DECOUPE_BLOC;
    mc.lire_apres_ecriture        = 1;
    mc.fermer_envoi_avant_lecture = 0;   /* PAS de demi-close : conn tenue idle keep-alive */
    mc.timeout_lecture_ms         = hold_ms; /* lit la reponse puis bloque sur recv -> idle */
    mc.fermer_apres_ecriture      = 0;
    mc.garder_ouvert_ms           = 0;
    c->pair = owl_mock_peer_demarre(&mc);
}

/* Pair court FRAIS : emet un GET, demi-ferme, lit la reponse jusqu'a EOF. */
static void mp_demarre_frais(MP* c, int port, int timeout_lecture_ms) {
    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                       = OWL_MOCK_ROLE_CONNECTE;
    mc.hote                       = "127.0.0.1";
    mc.port                       = port;
    mc.octets                     = c->requete;
    mc.octets_len                 = strlen(c->requete);
    mc.decoupe                    = OWL_MOCK_DECOUPE_BLOC;
    mc.lire_apres_ecriture        = 1;
    mc.fermer_envoi_avant_lecture = 1;
    mc.timeout_lecture_ms         = timeout_lecture_ms;
    mc.fermer_apres_ecriture      = 1;
    c->pair = owl_mock_peer_demarre(&mc);
}

static void mp_joint(MP* c)  { if (c->pair) owl_mock_peer_joint(c->pair); }
static void mp_libere(MP* c) { if (c->pair) { owl_mock_peer_libere(c->pair); c->pair = NULL; } }
static const char* mp_recu(const MP* c) {
    if (!c->pair) return "";
    size_t l = 0;
    return owl_mock_peer_recu(c->pair, &l);
}

/* ================================================================
 * FAMILLE 0 — discriminant de famine.
 * ================================================================ */

#define KA_W 4
#define KA_N (KA_W + 2)   /* 6 connexions idle > 4 workers */
#define KA_HOLD_MS 8000   /* > timeout_inactivite_ms : garanti idle sur la fenetre */
/* Sans fix : la fraiche attend qu'un worker se libere d'une attente d'inactivite
 * (~5000 ms). Avec fix : aucun worker retenu, servie en dizaines de ms. Borne
 * large sous 5000, large au-dessus du temps attendu (CI margin). */
#define KA_BORNE_FRAICHE_MS 1500

static void famille_0_famine(void) {
    g_famille = FAM_FAMINE;

    OwlHttpServeurConfig cfg;
    owl_http_serveur_config_defaut(&cfg);
    cfg.handler_rep = handler_court;

    OwlTcpListener l;
    if (!owl_tcp_listener_ouvre(&l, "127.0.0.1", 0, KA_N + 8, false)) {
        CHECK(0, "ecoute_impossible");
        return;
    }

    OwlTcpPoolConfig pc;
    owl_tcp_pool_config_defaut(&pc);
    pc.nb_workers = KA_W;

    OwlTcpPool* pool = owl_http_serveur_pool_demarre(&l, &cfg, &pc);
    CHECK(pool != NULL, "pool_demarre");
    if (!pool) { owl_tcp_listener_ferme(&l); return; }

    int port = owl_tcp_listener_port(&l);

    /* N connexions keep-alive tenues idle : sans fix, elles collent les KA_W
     * workers (le surplus attend en file). */
    MP idle[KA_N];
    char chemin[32];
    for (int i = 0; i < KA_N; i++) {
        snprintf(chemin, sizeof(chemin), "/idle%d", i);
        mp_prepare_ka(&idle[i], chemin);
        mp_demarre_idle(&idle[i], port, KA_HOLD_MS);
    }

    /* Laisse les idle s'etablir et servir leur req1 (worker colle / garage). */
    KA_SLEEP(400);

    MP frais;
    mp_prepare_ka(&frais, "/court");
    uint64_t t0 = owl_tcp_server_horloge_ms();
    mp_demarre_frais(&frais, port, 8000);
    mp_joint(&frais);
    uint64_t duree = owl_tcp_server_horloge_ms() - t0;

    CHECK(strstr(mp_recu(&frais), "court-ok") != NULL, "fraiche_recoit_sa_reponse");
    CHECK(duree < KA_BORNE_FRAICHE_MS,
          "fraiche_servie_sans_attendre_un_worker_colle_par_un_idle");
    if (duree >= KA_BORNE_FRAICHE_MS) {
        fprintf(stderr, "  [f0] duree_fraiche=%llums (borne=%dms)\n",
                (unsigned long long)duree, KA_BORNE_FRAICHE_MS);
    }

    for (int i = 0; i < KA_N; i++) mp_joint(&idle[i]);
    for (int i = 0; i < KA_N; i++) mp_libere(&idle[i]);
    mp_libere(&frais);

    owl_tcp_pool_arrete(pool);
    owl_tcp_listener_ferme(&l);
}

/* ================================================================
 * FAMILLE 1 — park -> resume (correction + comptage).
 *
 * Client socket manuel a deux phases : req1 keep-alive, lit resp1, ATTEND
 * (connexion garee sur le reacteur), req2 sur la MEME socket (Connection:
 * close pour fermer net cote serveur), lit resp2. Les deux reponses doivent
 * etre correctes (parseur reutilise). Comptage : chaque connexion = 1 servie.
 * ================================================================ */

typedef struct {
    int connecte;
    int resp1_ok;
    int resp2_ok;
} KaDeuxPhases;

static KaDeuxPhases client_deux_phases(const char* hote, int port,
                                       int attente_park_ms, int timeout_lecture_ms) {
    KaDeuxPhases r; memset(&r, 0, sizeof(r));

#ifdef _WIN32
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) return r;
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return r;
#endif

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons((unsigned short)port);
    inet_pton(AF_INET, hote, &addr.sin_addr);

    if (connect(s, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
#ifdef _WIN32
        closesocket(s);
#else
        close(s);
#endif
        return r;
    }
    r.connecte = 1;

#ifdef _WIN32
    DWORD tv = (DWORD)timeout_lecture_ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec  = timeout_lecture_ms / 1000;
    tv.tv_usec = (timeout_lecture_ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
#endif

    /* Phase 1 : req1 keep-alive, lire jusqu'a "court-ok". */
    static const char req1[] = "GET /un HTTP/1.1\r\nHost: h\r\nConnection: keep-alive\r\n\r\n";
    send(s, req1, (int)(sizeof(req1) - 1), 0);

    char buf1[1024]; int len1 = 0;
    for (;;) {
        char tmp[512];
        int n = recv(s, tmp, (int)sizeof(tmp), 0);
        if (n <= 0) break;
        int place = (int)sizeof(buf1) - 1 - len1;
        int cp = n < place ? n : place;
        if (cp <= 0) break;
        memcpy(buf1 + len1, tmp, (size_t)cp);
        len1 += cp;
        buf1[len1] = '\0';
        if (strstr(buf1, "court-ok") != NULL) break;
    }
    r.resp1_ok = (strstr(buf1, "court-ok") != NULL);

    /* Connexion garee sur le reacteur pendant cette attente (aucun worker). */
    KA_SLEEP(attente_park_ms);

    /* Phase 2 : req2 sur la MEME socket, Connection: close. */
    static const char req2[] = "GET /deux HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n";
    send(s, req2, (int)(sizeof(req2) - 1), 0);

    char buf2[1024]; int len2 = 0;
    for (;;) {
        char tmp[512];
        int n = recv(s, tmp, (int)sizeof(tmp), 0);
        if (n <= 0) break;
        int place = (int)sizeof(buf2) - 1 - len2;
        int cp = n < place ? n : place;
        if (cp <= 0) break;
        memcpy(buf2 + len2, tmp, (size_t)cp);
        len2 += cp;
        buf2[len2] = '\0';
        if (strstr(buf2, "court-ok") != NULL) break;
    }
    r.resp2_ok = (strstr(buf2, "court-ok") != NULL);

#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
    return r;
}

#define KA_PR_N 3            /* < nb_workers : chacune park puis resume */
#define KA_PR_ATTENTE_MS 350 /* connexion garee pendant ce creux */

typedef struct {
    const char* hote;
    int         port;
    KaDeuxPhases res;
} PrArg;

#ifdef _WIN32
static DWORD WINAPI pr_thread_fn(LPVOID arg) {
#else
static void* pr_thread_fn(void* arg) {
#endif
    PrArg* a = (PrArg*)arg;
    a->res = client_deux_phases(a->hote, a->port, KA_PR_ATTENTE_MS, 6000);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static void famille_1_park_resume(void) {
    g_famille = FAM_PARK_RESUME;

    OwlHttpServeurConfig cfg;
    owl_http_serveur_config_defaut(&cfg);
    cfg.handler_rep = handler_court;

    OwlTcpListener l;
    if (!owl_tcp_listener_ouvre(&l, "127.0.0.1", 0, KA_PR_N + 8, false)) {
        CHECK(0, "pr_ecoute_impossible");
        return;
    }

    OwlTcpPoolConfig pc;
    owl_tcp_pool_config_defaut(&pc);
    pc.nb_workers = KA_W;

    OwlTcpPool* pool = owl_http_serveur_pool_demarre(&l, &cfg, &pc);
    CHECK(pool != NULL, "pr_pool_demarre");
    if (!pool) { owl_tcp_listener_ferme(&l); return; }

    int port = owl_tcp_listener_port(&l);

    PrArg args[KA_PR_N];
#ifdef _WIN32
    HANDLE th[KA_PR_N];
#else
    pthread_t th[KA_PR_N];
#endif
    for (int i = 0; i < KA_PR_N; i++) {
        args[i].hote = "127.0.0.1";
        args[i].port = port;
        memset(&args[i].res, 0, sizeof(args[i].res));
#ifdef _WIN32
        th[i] = CreateThread(NULL, 0, pr_thread_fn, &args[i], 0, NULL);
#else
        pthread_create(&th[i], NULL, pr_thread_fn, &args[i]);
#endif
    }

    int phase2_ok = 0, phase1_ok = 0;
    for (int i = 0; i < KA_PR_N; i++) {
#ifdef _WIN32
        WaitForSingleObject(th[i], 20000);
        CloseHandle(th[i]);
#else
        pthread_join(th[i], NULL);
#endif
        if (args[i].res.resp1_ok) phase1_ok++;
        if (args[i].res.resp2_ok) phase2_ok++;
    }

    CHECK(phase1_ok == KA_PR_N, "pr_toutes_req1_servies");
    CHECK(phase2_ok == KA_PR_N, "pr_toutes_req2_servies_apres_park");
    if (phase2_ok != KA_PR_N) {
        fprintf(stderr, "  [f1] req1=%d/%d req2=%d/%d\n",
                phase1_ok, KA_PR_N, phase2_ok, KA_PR_N);
    }

    /* Comptage : chaque connexion ne compte qu'une fois (differe au finalize). */
    size_t servies = owl_tcp_pool_connexions_servies(pool);
    CHECK(servies == (size_t)KA_PR_N, "pr_chaque_connexion_comptee_une_fois");
    if (servies != (size_t)KA_PR_N) {
        fprintf(stderr, "  [f1] servies=%u (attendu=%d)\n", (unsigned)servies, KA_PR_N);
    }

    /* Le pic de workers simultanes ne depasse jamais le plafond. */
    CHECK(owl_tcp_pool_pic_simultanees(pool) <= (size_t)KA_W,
          "pr_pic_workers_sous_plafond");

    owl_tcp_pool_arrete(pool);
    owl_tcp_listener_ferme(&l);
}

/* ================================================================
 * Point d'entree
 * ================================================================ */

int http_reacteur_keepalive_self_test_run(void) {
    printf("== Keep-alive evenementiel : park/resume (fix/2588) ==\n");

    famille_0_famine();
    famille_1_park_resume();

    int tp = 0, tf = 0;
    for (int i = 0; i < FAM_NB; i++) { tp += g_pass[i]; tf += g_fail[i]; }

    printf("   f0 discriminant de famine (idle non bloquant)  : %d/%d\n",
           g_pass[0], g_pass[0] + g_fail[0]);
    printf("   f1 park -> resume (correction + comptage)       : %d/%d\n",
           g_pass[1], g_pass[1] + g_fail[1]);
    printf("   TOTAL keep-alive evenementiel                   : %d/%d\n", tp, tp + tf);
    return tf;
}
