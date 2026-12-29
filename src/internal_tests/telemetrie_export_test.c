// SPDX-License-Identifier: AGPL-3.0-only
/* telemetrie_export_test.c — 
 *
 * Couverture du moteur d'export de telemetrie (src/owl_telemetrie.c) : la
 * file plate bornee, le thread exporteur, la serialisation OTLP/HTTP+JSON
 * et le transport (direct, proxy forward, TLS verify + CA custom).
 *
 * ================= CE QUI PROTEGE DES VERTS FAUX =================
 *
 * Un « le sink a recu quelque chose » est trivialement vert sur un sink
 * qui n'a rien recu. Garde-fous appliques a chaque famille :
 *
 *   a. CONTROLE POSITIF : le corps capture par le sink est asserte au
 *      niveau du CONTENU (service.name, nom de metrique, asInt exact du
 *      compteur, presence des deux traitements). Si le POST n'arrivait
 *      pas, ces sous-chaines manqueraient.
 *   b. CONTROLE NEGATIF TLS : le MEME montage sans la CA custom doit
 *      ECHOUER (chaine non verifiee) — sans quoi le vert positif ne
 *      prouverait pas que la CA custom est reellement chargee et verifiee.
 *   c. PROXY : le mock proxy asserte avoir recu une ligne de requete en
 *      FORME ABSOLUE (POST http://hote:port/...). L'endpoint pointe vers
 *      une IP non routable : si le proxy n'etait pas emprunte, aucun POST
 *      n'aboutirait.
 *
 * Les familles de cycle de vie (thread off quand desactive, drop-new,
 * flush synchrone, join a l'arret) n'ont pas besoin de reseau.
 *
 * Execute via `owl --self-test-net` (cf. main.c). Pas de vm_init : le
 * moteur est 100 % C, il ne touche jamais la VM (regle d'or GC).
 * ================================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../owl_telemetrie.h"
#include "../net_tcp_tls.h"
#include "../net_tls_server.h"
#include "../net_tcp_server.h"
#include "../http_server.h"
#include "../http_exec.h"
#include "fixture_unique.h"

#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/pk.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/x509_crt.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef HANDLE tx_thread_t;
  typedef SOCKET tx_socket_t;
  #define TX_INVALID   INVALID_SOCKET
  #define TX_CLOSE     closesocket
  #define TX_SHUT_WR   SD_SEND
  #define TX_SLEEP(ms) Sleep((DWORD)(ms))
  #define tx_putenv    _putenv
#else
  #include <pthread.h>
  #include <sys/socket.h>
  #include <sys/select.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  #include <time.h>
  typedef pthread_t tx_thread_t;
  typedef int tx_socket_t;
  #define TX_INVALID   (-1)
  #define TX_CLOSE     close
  #define TX_SHUT_WR   SHUT_WR
  static void tx_sleep_ms(int ms) {
      struct timespec ts; ts.tv_sec = ms / 1000;
      ts.tv_nsec = (long)(ms % 1000) * 1000000L; nanosleep(&ts, NULL);
  }
  #define TX_SLEEP(ms) tx_sleep_ms((int)(ms))
  #define tx_putenv    putenv
#endif

/* ================================================================
 * Comptage
 * ================================================================ */

#define TX_NB_FAMILLES 5
static int g_pass[TX_NB_FAMILLES];
static int g_fail[TX_NB_FAMILLES];
static int g_famille = 0;

/* Horloge monotone (ms) pour mesurer qu'un flush revient borne. */
static uint64_t tx_now_ms(void) {
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
#endif
}

static void compte(int ok, const char* label, int ligne) {
    int f = (g_famille >= 0 && g_famille < TX_NB_FAMILLES) ? g_famille : 0;
    if (ok) g_pass[f]++;
    else { g_fail[f]++; fprintf(stderr, "  FAIL F%d [%s] (ligne %d)\n", f + 1, label, ligne); }
}
#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* ================================================================
 * Mock sink/proxy en clair : accepte UNE connexion, lit la requete
 * (entetes + corps selon Content-Length) et repond 200.
 * ================================================================ */

#define TX_CAP (64 * 1024)

typedef struct {
    int         port;
    int         pret;
    int         demarre;
    int         stall;                 /* 1 -> accepte mais ne repond JAMAIS */
    char        requete[TX_CAP + 1];   /* ligne + entetes */
    char        corps[TX_CAP + 1];     /* corps capture */
    size_t      corps_len;
    tx_thread_t thread;
} MockSink;

static tx_socket_t tx_accept_one(MockSink* m) {
    tx_socket_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == TX_INVALID) return TX_INVALID;
    int un = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&un, sizeof(un));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) { TX_CLOSE(srv); return TX_INVALID; }
    socklen_t alen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &alen) != 0 || listen(srv, 1) != 0) {
        TX_CLOSE(srv); return TX_INVALID;
    }
    m->port = ntohs(addr.sin_port);
    m->pret = 1;
    fd_set rd; FD_ZERO(&rd); FD_SET(srv, &rd);
    struct timeval tv; tv.tv_sec = 5; tv.tv_usec = 0;
    tx_socket_t cli = TX_INVALID;
    if (select((int)srv + 1, &rd, NULL, NULL, &tv) > 0) cli = accept(srv, NULL, NULL);
    TX_CLOSE(srv);
    return cli;
}

static void tx_sert(MockSink* m, tx_socket_t cli) {
    /* Lit les entetes jusqu'au CRLFCRLF. */
    char buf[TX_CAP + 1];
    size_t len = 0;
    size_t hdr_end = 0;
    while (len < TX_CAP) {
        int fini = 0;
        for (size_t i = 3; i < len; i++)
            if (buf[i-3]=='\r'&&buf[i-2]=='\n'&&buf[i-1]=='\r'&&buf[i]=='\n') { hdr_end = i + 1; fini = 1; break; }
        if (fini) break;
        int n = recv(cli, buf + len, (int)(TX_CAP - len), 0);
        if (n <= 0) break;
        len += (size_t)n;
    }
    buf[len] = '\0';
    size_t hl = hdr_end < sizeof(m->requete) ? hdr_end : sizeof(m->requete) - 1;
    memcpy(m->requete, buf, hl);
    m->requete[hl] = '\0';

    /* Content-Length -> lit le corps. Recherche insensible a la casse. */
    size_t clen = 0;
    for (size_t i = 0; i + 15 < len; i++) {
        if (strncasecmp(buf + i, "Content-Length:", 15) == 0) {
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
    while (m->corps_len < clen && m->corps_len < TX_CAP) {
        int n = recv(cli, m->corps + m->corps_len, (int)(clen - m->corps_len), 0);
        if (n <= 0) break;
        m->corps_len += (size_t)n;
    }
    m->corps[m->corps_len] = '\0';

    const char* rep = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
    send(cli, rep, (int)strlen(rep), 0);
    shutdown(cli, TX_SHUT_WR);
    char poub[256];
    int garde = 0;
    while (garde++ < 32) { int n = recv(cli, poub, sizeof(poub), 0); if (n <= 0) break; }
    TX_CLOSE(cli);
}

/* Pair muet : accepte, draine ce qui arrive mais ne repond JAMAIS.
 * Sort quand le client, apres son timeout de reponse, ferme sa socket
 * (recv renvoie 0). Sert a prouver que le client avorte dans son timeout
 * au lieu de bloquer indefiniment dans recv(). */
static void tx_stall(MockSink* m, tx_socket_t cli) {
    (void)m;
    char poub[1024];
    for (;;) {
        int n = recv(cli, poub, sizeof(poub), 0);
        if (n <= 0) break;
    }
    TX_CLOSE(cli);
}

#ifdef _WIN32
static DWORD WINAPI tx_thread_fn(LPVOID arg) {
#else
static void* tx_thread_fn(void* arg) {
#endif
    MockSink* m = (MockSink*)arg;
    tx_socket_t cli = tx_accept_one(m);
    m->pret = 1;
    if (cli != TX_INVALID) {
        if (m->stall) tx_stall(m, cli);
        else          tx_sert(m, cli);
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static int mock_demarre_ex(MockSink* m, int stall) {
    memset(m, 0, sizeof(*m));
    m->stall = stall;
#ifdef _WIN32
    m->thread = CreateThread(NULL, 0, tx_thread_fn, m, 0, NULL);
    if (!m->thread) return 0;
#else
    if (pthread_create(&m->thread, NULL, tx_thread_fn, m) != 0) return 0;
#endif
    m->demarre = 1;
    int attendu = 0;
    while (m->port == 0 && attendu < 2000) { TX_SLEEP(10); attendu += 10; }
    return m->port > 0;
}

static int mock_demarre(MockSink* m) { return mock_demarre_ex(m, 0); }

static void mock_joint(MockSink* m) {
    if (!m->demarre) return;
#ifdef _WIN32
    WaitForSingleObject(m->thread, 15000);
    CloseHandle(m->thread);
#else
    pthread_join(m->thread, NULL);
#endif
    m->demarre = 0;
}

/* ================================================================
 * Materiel TLS auto-signe (CN=localhost) — pour la famille TLS.
 * ================================================================ */

static char g_cert_pem[4096];
static char g_cle_pem[2048];

static int genere_cert(void) {
    mbedtls_entropy_context  ent;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_pk_context       cle;
    mbedtls_x509write_cert   crt;
    unsigned char            serie[1] = { 1 };
    int ok = 0;
    mbedtls_entropy_init(&ent);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_pk_init(&cle);
    mbedtls_x509write_crt_init(&crt);
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent,
                              (const unsigned char*)"owl-tele-test", 13) != 0) goto fin;
    if (mbedtls_pk_setup(&cle, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) goto fin;
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(cle),
                            mbedtls_ctr_drbg_random, &drbg) != 0) goto fin;
    if (mbedtls_pk_write_key_pem(&cle, (unsigned char*)g_cle_pem, sizeof(g_cle_pem)) != 0) goto fin;
    mbedtls_x509write_crt_set_subject_key(&crt, &cle);
    mbedtls_x509write_crt_set_issuer_key(&crt, &cle);
    if (mbedtls_x509write_crt_set_subject_name(&crt, "CN=localhost") != 0) goto fin;
    if (mbedtls_x509write_crt_set_issuer_name(&crt, "CN=localhost") != 0) goto fin;
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    if (mbedtls_x509write_crt_set_serial_raw(&crt, serie, sizeof(serie)) != 0) goto fin;
    if (mbedtls_x509write_crt_set_validity(&crt, "20250101000000", "20350101000000") != 0) goto fin;
    if (mbedtls_x509write_crt_set_basic_constraints(&crt, 1, -1) != 0) goto fin;
    if (mbedtls_x509write_crt_pem(&crt, (unsigned char*)g_cert_pem, sizeof(g_cert_pem),
                                  mbedtls_ctr_drbg_random, &drbg) != 0) goto fin;
    ok = 1;
fin:
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&cle);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&ent);
    return ok;
}

/* Sink TLS : serveur HTTP reel (pool) dont le handler capture le corps. */
static char   g_tls_corps[TX_CAP + 1];
static size_t g_tls_corps_len = 0;

static OwlHttpRep* handler_capture_rep(const OwlHttpRequete* req, void* user) {
    (void)user;
    g_tls_corps_len = 0;
    if (req->corps && req->corps_len > 0) {
        size_t n = req->corps_len < TX_CAP ? req->corps_len : TX_CAP;
        memcpy(g_tls_corps, req->corps, n);
        g_tls_corps_len = n;
        g_tls_corps[n] = '\0';
    }
    return owl_http_rep_cree_tampon(200, "application/json", "{}", 2);
}

typedef struct {
    OwlTcpListener       l;
    OwlHttpServeurConfig cfg;
    OwlTcpPool*          pool;
    int                  port;
} SinkTls;

static int sinktls_demarre(SinkTls* a, OwlTlsServeurMateriel* mat) {
    memset(a, 0, sizeof(*a));
    owl_http_serveur_config_defaut(&a->cfg);
    a->cfg.handler_rep = handler_capture_rep;
    if (!owl_tcp_listener_ouvre(&a->l, "127.0.0.1", 0, 8, false)) return 0;
    OwlTcpPoolConfig pc;
    owl_tcp_pool_config_defaut(&pc);
    pc.nb_workers = 2;
    pc.connexions_max = 4;
    pc.tls = mat;
    pc.tls_handshake_timeout_ms = 5000;
    a->pool = owl_http_serveur_pool_demarre(&a->l, &a->cfg, &pc);
    if (!a->pool) { owl_tcp_listener_ferme(&a->l); return 0; }
    a->port = owl_tcp_listener_port(&a->l);
    return 1;
}

static void sinktls_arrete(SinkTls* a) {
    if (a->pool) owl_tcp_pool_arrete(a->pool);
    owl_tcp_listener_ferme(&a->l);
    a->pool = NULL;
}

/* ================================================================
 * F1 — chemin direct en clair : thread exporteur + flush + JSON.
 * ================================================================ */

static void famille_f1(void) {
    g_famille = 0;

    MockSink sink;
    if (!mock_demarre(&sink)) { CHECK(0, "f1_sink_demarre"); return; }

    OwlTelemetrieConfig cfg;
    owl_telemetrie_config_defaut(&cfg);
    cfg.actif = 1;
    snprintf(cfg.endpoint, sizeof(cfg.endpoint), "http://127.0.0.1:%d", sink.port);
    snprintf(cfg.service_nom, sizeof(cfg.service_nom), "owl-test");
    snprintf(cfg.service_version, sizeof(cfg.service_version), "9.9");
    cfg.flush_intervalle_ms = 60000;   /* pas de flush periodique parasite */

    CHECK(owl_telemetrie_init(&cfg), "f1_init");
    CHECK(owl_telemetrie_start(), "f1_start");
    CHECK(owl_telemetrie_thread_actif() == 1, "f1_thread_actif");

    owl_telemetrie_push_event("Foo", 1500,  1000000000ULL);
    owl_telemetrie_push_event("Foo", 25000, 2000000000ULL);
    owl_telemetrie_push_event("Bar", 300,   3000000000ULL);
    owl_telemetrie_flush();

    CHECK(owl_telemetrie_batches_envoyes() >= 1, "f1_un_lot_emis");

    owl_telemetrie_stop();
    CHECK(owl_telemetrie_thread_actif() == 0, "f1_thread_joint");
    owl_telemetrie_shutdown();

    mock_joint(&sink);

    const char* b = sink.corps;
    CHECK(sink.corps_len > 0, "f1_sink_a_recu_un_corps");
    CHECK(strstr(sink.requete, "POST /v1/metrics HTTP/1.1") != NULL, "f1_requete_post_metrics");
    CHECK(strstr(b, "\"service.name\"") != NULL, "f1_resource_service_name");
    CHECK(strstr(b, "owl-test") != NULL, "f1_service_nom_valeur");
    CHECK(strstr(b, "\"owl.traitement.appels\"") != NULL, "f1_metrique_compteur");
    CHECK(strstr(b, "\"owl.traitement.duree\"") != NULL, "f1_metrique_histogramme");
    CHECK(strstr(b, "\"asInt\":\"2\"") != NULL, "f1_compteur_foo_vaut_2");
    CHECK(strstr(b, "Foo") != NULL, "f1_traitement_foo_present");
    CHECK(strstr(b, "Bar") != NULL, "f1_traitement_bar_present");
    if (sink.corps_len == 0 || !strstr(b, "owl-test"))
        fprintf(stderr, "  [f1] corps=[%.*s]\n", (int)sink.corps_len, b);
}

/* ================================================================
 * F2 — cycle de vie SANS reseau : thread off si desactive, drop-new,
 *      flush synchrone sans thread.
 * ================================================================ */

static void famille_f2(void) {
    g_famille = 1;

    /* --- 2.1 desactive : AUCUN thread --- */
    {
        OwlTelemetrieConfig cfg;
        owl_telemetrie_config_defaut(&cfg);
        cfg.actif = 0;
        CHECK(owl_telemetrie_init(&cfg), "f2_1_init_desactive");
        CHECK(owl_telemetrie_start(), "f2_1_start_desactive_ok");
        CHECK(owl_telemetrie_thread_actif() == 0, "f2_1_zero_thread");
        owl_telemetrie_push_event("Ignore", 10, 1);   /* no-op */
        CHECK(owl_telemetrie_dropped_count() == 0, "f2_1_push_noop");
        owl_telemetrie_shutdown();
    }

    /* --- 2.2 drop-new : file bornee a 2, 5 pousses -> 3 pertes --- */
    {
        OwlTelemetrieConfig cfg;
        owl_telemetrie_config_defaut(&cfg);
        cfg.actif = 1;
        cfg.file_capacite = 2;
        snprintf(cfg.endpoint, sizeof(cfg.endpoint), "http://127.0.0.1:9");  /* jamais contacte */
        CHECK(owl_telemetrie_init(&cfg), "f2_2_init");
        /* pas de start : aucun drain, la file se remplit puis sature */
        for (int i = 0; i < 5; i++) owl_telemetrie_push_event("X", 1, (uint64_t)i);
        CHECK(owl_telemetrie_dropped_count() == 3, "f2_2_drop_new_trois_pertes");
        owl_telemetrie_shutdown();   /* libere les 2 restants */
    }
}

/* ================================================================
 * F3 — proxy forward (HTTP clair) : la requete part en forme absolue
 *      vers le proxy, pas vers l'origine (non routable).
 * ================================================================ */

static void famille_f3(void) {
    g_famille = 2;

    MockSink proxy;
    if (!mock_demarre(&proxy)) { CHECK(0, "f3_proxy_demarre"); return; }

    OwlTelemetrieConfig cfg;
    owl_telemetrie_config_defaut(&cfg);
    cfg.actif = 1;
    /* Origine deliberement non routable : seule une sortie par le proxy
     * peut aboutir. */
    snprintf(cfg.endpoint, sizeof(cfg.endpoint), "http://10.255.255.1:4318");
    snprintf(cfg.service_nom, sizeof(cfg.service_nom), "owl-proxy");
    snprintf(cfg.proxy, sizeof(cfg.proxy), "http://127.0.0.1:%d", proxy.port);
    cfg.flush_intervalle_ms = 60000;

    CHECK(owl_telemetrie_init(&cfg), "f3_init");
    /* pas de thread : flush synchrone */
    owl_telemetrie_push_event("Tache", 500, 1000000000ULL);
    owl_telemetrie_flush();
    CHECK(owl_telemetrie_batches_envoyes() >= 1, "f3_lot_emis_via_proxy");
    owl_telemetrie_shutdown();

    mock_joint(&proxy);

    CHECK(strstr(proxy.requete,
                 "POST http://10.255.255.1:4318/v1/metrics HTTP/1.1") != NULL,
          "f3_requete_forme_absolue_vers_proxy");
    CHECK(proxy.corps_len > 0 && strstr(proxy.corps, "owl-proxy") != NULL,
          "f3_corps_otlp_passe_par_le_proxy");
    if (!strstr(proxy.requete, "10.255.255.1:4318/v1/metrics"))
        fprintf(stderr, "  [f3] requete=[%s]\n", proxy.requete);
}

/* ================================================================
 * F4 — TLS : verify CHAIN + CA custom. Positif (CA fournie) puis
 *      negatif (CA absente -> chaine non verifiee -> aucun POST).
 * ================================================================ */

static void famille_f4(void) {
    g_famille = 3;

    if (!genere_cert()) { CHECK(0, "f4_cert_genere"); return; }
    char err[256] = {0};
    OwlTlsServeurMateriel* mat = owl_tls_serveur_materiel_cree(g_cert_pem, g_cle_pem, err, sizeof(err));
    if (!mat) { CHECK(0, "f4_materiel_tls"); return; }

    /* Ecrit le cert dans un fichier temporaire -> ca_path du client. */
    char capath[128];
    fixture_unique(capath, sizeof(capath), "_owl_tele_ca_", ".pem");
    FILE* f = fopen(capath, "wb");
    if (!f) { CHECK(0, "f4_ecrit_ca"); owl_tls_serveur_materiel_libere(mat); return; }
    fwrite(g_cert_pem, 1, strlen(g_cert_pem), f);
    fclose(f);

    /* --- 4.1 POSITIF : CA custom fournie, chaine verifiee --- */
    {
        SinkTls sink;
        if (!sinktls_demarre(&sink, mat)) { CHECK(0, "f4_1_sink_tls"); }
        else {
            g_tls_corps_len = 0;
            OwlTelemetrieConfig cfg;
            owl_telemetrie_config_defaut(&cfg);
            cfg.actif = 1;
            snprintf(cfg.endpoint, sizeof(cfg.endpoint), "https://127.0.0.1:%d", sink.port);
            snprintf(cfg.service_nom, sizeof(cfg.service_nom), "owl-tls");
            snprintf(cfg.ca_path, sizeof(cfg.ca_path), "%s", capath);
            cfg.verify_level = OWL_TLS_VERIFY_CHAIN;   /* chaine verifiee, hostname ignore */
            cfg.flush_intervalle_ms = 60000;

            CHECK(owl_telemetrie_init(&cfg), "f4_1_init");
            owl_telemetrie_push_event("Chiffre", 1234, 1000000000ULL);
            owl_telemetrie_flush();
            CHECK(owl_telemetrie_batches_envoyes() >= 1, "f4_1_lot_emis_tls");
            owl_telemetrie_shutdown();

            CHECK(g_tls_corps_len > 0, "f4_1_sink_tls_a_recu");
            CHECK(strstr(g_tls_corps, "owl-tls") != NULL, "f4_1_corps_service_tls");
            CHECK(strstr(g_tls_corps, "Chiffre") != NULL, "f4_1_traitement_chiffre");
            sinktls_arrete(&sink);
        }
    }

    /* --- 4.2 NEGATIF : pas de CA custom -> self-signed non trustee --- */
    {
        SinkTls sink;
        if (!sinktls_demarre(&sink, mat)) { CHECK(0, "f4_2_sink_tls"); }
        else {
            g_tls_corps_len = 0;
            OwlTelemetrieConfig cfg;
            owl_telemetrie_config_defaut(&cfg);
            cfg.actif = 1;
            snprintf(cfg.endpoint, sizeof(cfg.endpoint), "https://127.0.0.1:%d", sink.port);
            cfg.ca_path[0] = '\0';                     /* bundle Mozilla seul */
            cfg.verify_level = OWL_TLS_VERIFY_CHAIN;
            cfg.flush_intervalle_ms = 60000;

            CHECK(owl_telemetrie_init(&cfg), "f4_2_init");
            owl_telemetrie_push_event("Chiffre", 1234, 1000000000ULL);
            owl_telemetrie_flush();
            CHECK(owl_telemetrie_batches_envoyes() == 0, "f4_2_aucun_lot_sans_ca");
            owl_telemetrie_shutdown();

            CHECK(g_tls_corps_len == 0, "f4_2_sink_tls_rien_recu");
            sinktls_arrete(&sink);
        }
    }

    owl_tls_serveur_materiel_libere(mat);
    remove(capath);
}

/* ================================================================
 * F5 — pair muet : un collecteur qui accepte puis ne repond jamais ne
 *      doit PAS bloquer indefiniment. L'envoi avorte dans ~le timeout de
 *      reponse (SO_RCVTIMEO) et flush() revient borne — sinon le thread
 *      principal gelerait au teardown.
 * ================================================================ */

#define TX_PLAFOND_MS 3000   /* flush doit revenir bien avant (timeouts = 500 ms) */

static void famille_f5(void) {
    g_famille = 4;

    /* --- 5.1 direct (sans thread) : flush draine sur l'appelant --- */
    {
        MockSink sink;
        if (!mock_demarre_ex(&sink, 1)) { CHECK(0, "f5_1_sink_muet"); }
        else {
            OwlTelemetrieConfig cfg;
            owl_telemetrie_config_defaut(&cfg);
            cfg.actif = 1;
            snprintf(cfg.endpoint, sizeof(cfg.endpoint), "http://127.0.0.1:%d", sink.port);
            cfg.timeout_connexion_ms = 500;
            cfg.timeout_reponse_ms   = 500;
            cfg.flush_intervalle_ms  = 60000;

            CHECK(owl_telemetrie_init(&cfg), "f5_1_init");
            owl_telemetrie_push_event("Muet", 100, 1000000000ULL);
            uint64_t t0 = tx_now_ms();
            owl_telemetrie_flush();                 /* pas de thread -> envoi direct */
            uint64_t dt = tx_now_ms() - t0;
            CHECK(dt < TX_PLAFOND_MS, "f5_1_flush_revient_borne");
            CHECK(owl_telemetrie_batches_envoyes() == 0, "f5_1_aucun_lot_pair_muet");
            owl_telemetrie_shutdown();
            mock_joint(&sink);
            if (dt >= TX_PLAFOND_MS)
                fprintf(stderr, "  [f5.1] flush=%llums\n", (unsigned long long)dt);
        }
    }

    /* --- 5.2 avec thread : flush() signale, le thread avorte le lot sur
     *      le recv borne et signale flush_done -> flush revient borne --- */
    {
        MockSink sink;
        if (!mock_demarre_ex(&sink, 1)) { CHECK(0, "f5_2_sink_muet"); }
        else {
            OwlTelemetrieConfig cfg;
            owl_telemetrie_config_defaut(&cfg);
            cfg.actif = 1;
            snprintf(cfg.endpoint, sizeof(cfg.endpoint), "http://127.0.0.1:%d", sink.port);
            cfg.timeout_connexion_ms = 500;
            cfg.timeout_reponse_ms   = 500;
            cfg.flush_intervalle_ms  = 60000;

            CHECK(owl_telemetrie_init(&cfg), "f5_2_init");
            CHECK(owl_telemetrie_start(), "f5_2_start");
            owl_telemetrie_push_event("Muet", 100, 1000000000ULL);
            uint64_t t0 = tx_now_ms();
            owl_telemetrie_flush();
            uint64_t dt = tx_now_ms() - t0;
            CHECK(dt < TX_PLAFOND_MS, "f5_2_flush_thread_revient_borne");
            owl_telemetrie_stop();
            CHECK(owl_telemetrie_thread_actif() == 0, "f5_2_thread_joint");
            owl_telemetrie_shutdown();
            mock_joint(&sink);
            if (dt >= TX_PLAFOND_MS)
                fprintf(stderr, "  [f5.2] flush=%llums\n", (unsigned long long)dt);
        }
    }
}

/* ================================================================
 * Point d'entree
 * ================================================================ */

int telemetrie_export_self_test_run(void) {
    printf("== telemetrie export OTLP (feat/2794) ==\n");
    memset(g_pass, 0, sizeof(g_pass));
    memset(g_fail, 0, sizeof(g_fail));

#ifdef _WIN32
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    /* Neutralise les variables de proxy posees par un autre self-test du
     * meme binaire (sinon un no_proxy=127.0.0.1 ou un http_proxy stale
     * fausserait la resolution). */
    {
        static char e1[] = "http_proxy=";  static char e2[] = "HTTP_PROXY=";
        static char e3[] = "https_proxy="; static char e4[] = "HTTPS_PROXY=";
        static char e5[] = "no_proxy=";    static char e6[] = "NO_PROXY=";
        tx_putenv(e1); tx_putenv(e2); tx_putenv(e3);
        tx_putenv(e4); tx_putenv(e5); tx_putenv(e6);
    }

    famille_f1();
    famille_f2();
    famille_f3();
    famille_f4();
    famille_f5();

    int tp = 0, tf = 0;
    for (int i = 0; i < TX_NB_FAMILLES; i++) { tp += g_pass[i]; tf += g_fail[i]; }

    printf("   f1 direct clair + thread   : %d/%d\n", g_pass[0], g_pass[0] + g_fail[0]);
    printf("   f2 cycle de vie / file     : %d/%d\n", g_pass[1], g_pass[1] + g_fail[1]);
    printf("   f3 proxy forward           : %d/%d\n", g_pass[2], g_pass[2] + g_fail[2]);
    printf("   f4 TLS verify + CA custom  : %d/%d\n", g_pass[3], g_pass[3] + g_fail[3]);
    printf("   f5 pair muet / flush borne : %d/%d\n", g_pass[4], g_pass[4] + g_fail[4]);
    printf("   TOTAL telemetrie export    : %d/%d\n", tp, tp + tf);
    return tf;
}
