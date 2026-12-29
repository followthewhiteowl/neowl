// SPDX-License-Identifier: AGPL-3.0-only
/* Self-test : fuite d'etat mbedTLS sur echec de handshake TLS, cote clients
 * SQL (MSSQL / PostgreSQL / MySQL).
 *
 * Classe de bug (CWE-401) : quand le handshake TLS echoue (MITM, serveur
 * hostile, certificat refuse), l'etat mbedTLS deja alloue (contexte ssl,
 * config, chaine de CA chargee, buffers BIO) doit etre libere par le chemin
 * de fermeture d'echec de la connexion. S'il ne l'est pas, N reconnexions
 * sous echec de handshake font fuir la memoire (DoS lent).
 *
 * Detecteur :
 *   Un vrai compteur d'allocations mbedTLS n'est pas disponible dans ce
 *   build (MBEDTLS_PLATFORM_MEMORY et MBEDTLS_MEMORY_BUFFER_ALLOC_C sont
 *   desactives dans la config vendoree -> pas de hook calloc/free ni de
 *   mbedtls_memory_buffer_alloc_cur_get). On observe donc l'etat EN CHAMP,
 *   proxy deterministe de la liberation :
 *     - PostgreSQL / MySQL : apres un open() rate, c->tls.extra_ca_loaded
 *       doit valoir false. owl_tcp_close (le bug) le laisse a true ; seul
 *       owl_tls_close le remet a false en liberant la chaine de CA.
 *     - MSSQL : apres un open() rate, c->extra_ca_loaded doit valoir false
 *       ET c->bio.recv_buf doit valoir NULL. Le teardown inconditionnel du
 *       chemin d'echec de perform_tls_handshake est le seul a les liberer.
 *   On repete N fois par backend : aucune iteration ne doit laisser l'etat
 *   accroche (non-croissance observable). Un handshake qui se termine par
 *   une fermeture propre (conn_close) ne doit pas doubler-liberer.
 *
 * Harnais : mini-serveur loopback mono-connexion (socket OS brut, pas la
 * couche net_tcp cliente) qui amene le vrai client JUSTE AU handshake TLS
 * puis coupe -> le handshake echoue de maniere deterministe, apres que la
 * chaine de CA a ete chargee et le contexte ssl monte. */

#include "sql_postgres_conn.h"
#include "sql_mysql_conn.h"
#include "sql_mssql_conn.h"
#include "sql_mssql_prelogin.h"
#include "sql_mssql_packet.h"
#include "sql_mssql_tls.h"       /* OwlTdsTlsBio (champ .recv_buf = temoin) */
#include "net_tcp.h"             /* owl_tcp_global_init */
#include "net_le_buffer.h"
#include "sentinels.h"           /* OWL_SQL_TLS_VERIFIE_COMPLET */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  typedef HANDLE mock_thread_t;
  typedef SOCKET mock_socket_t;
  #define MOCK_CLOSESOCKET closesocket
  #define MOCK_BADSOCK     INVALID_SOCKET
#else
  #include <pthread.h>
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  typedef pthread_t mock_thread_t;
  typedef int mock_socket_t;
  #define MOCK_CLOSESOCKET close
  #define MOCK_BADSOCK     (-1)
#endif

/* CA bundle embarque (Mozilla, PEM) — sert de fichier CA valide pour que
 * extra_ca_loaded devienne true (temoin de la fuite). */
extern const unsigned char owl_ca_bundle[];
extern const unsigned int  owl_ca_bundle_len;

static int g_pass = 0;
static int g_fail = 0;

#define LEAK_CHECK(expr, label) do { \
    if (expr) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "  FAIL: %s (line %d)\n", label, __LINE__); } \
} while (0)

/* ================================================================
 * Fichier CA temporaire (valide) pour declencher extra_ca_loaded
 * ================================================================ */

static char g_ca_path[1024];

static bool write_temp_ca(void) {
#ifdef _WIN32
    char dir[MAX_PATH];
    DWORD n = GetTempPathA(sizeof(dir), dir);
    if (n == 0 || n >= sizeof(dir)) return false;
    snprintf(g_ca_path, sizeof(g_ca_path), "%sowl_tlsleak_ca.pem", dir);
#else
    snprintf(g_ca_path, sizeof(g_ca_path), "/tmp/owl_tlsleak_ca.pem");
#endif
    FILE* f = fopen(g_ca_path, "wb");
    if (!f) return false;
    size_t w = fwrite(owl_ca_bundle, 1, (size_t)owl_ca_bundle_len, f);
    fclose(f);
    return w == (size_t)owl_ca_bundle_len;
}

/* ================================================================
 * Mini-serveur loopback mono-connexion
 * ================================================================ */

typedef enum { MOCK_PG, MOCK_MYSQL, MOCK_MSSQL } MockKind;

typedef struct {
    MockKind      kind;
    int           port;
    volatile int  ready;
    mock_thread_t thread;
} TlsRejectMock;

static bool sock_send_all(mock_socket_t s, const void* buf, size_t len) {
    const char* p = (const char*)buf;
    size_t total = 0;
    while (total < len) {
        int n = send(s, p + total, (int)(len - total), 0);
        if (n <= 0) return false;
        total += (size_t)n;
    }
    return true;
}

/* Lit (et jette) jusqu'a len octets, une seule passe. */
static void sock_drain_some(mock_socket_t s, size_t len) {
    char tmp[2048];
    if (len > sizeof(tmp)) len = sizeof(tmp);
    (void)recv(s, tmp, (int)len, 0);
}

static bool sock_recv_exact(mock_socket_t s, void* buf, size_t len) {
    char* p = (char*)buf;
    size_t total = 0;
    while (total < len) {
        int n = recv(s, p + total, (int)(len - total), 0);
        if (n <= 0) return false;
        total += (size_t)n;
    }
    return true;
}

/* Handshake MySQL initial (server -> client), capture valide reutilisee des
 * tests wire. Annonce CAP_SSL (bit 11, present dans cap_low 0xFFFF). */
static const uint8_t k_mysql_handshake[] = {
    0x0A,
    '8','.','0','.','3','5', 0x00,
    0x2A, 0x00, 0x00, 0x00,
    1, 2, 3, 4, 5, 6, 7, 8,
    0x00,
    0xFF, 0xFF,
    0x2D,
    0x02, 0x00,
    0xFF, 0xDF,
    0x15,
    0,0,0,0,0,0,0,0,0,0,
    9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 0x00,
    'c','a','c','h','i','n','g','_','s','h','a','2','_','p','a','s','s','w','o','r','d', 0x00
};

static void serve_client(TlsRejectMock* m, mock_socket_t cli) {
    switch (m->kind) {
    case MOCK_PG: {
        /* Le client envoie SSLRequest (8 octets) ; on repond 'S' (TLS
         * accepte) puis on draine son ClientHello et on coupe -> le
         * handshake TLS cote client echoue sur EOF. */
        uint8_t ssl_req[8];
        if (!sock_recv_exact(cli, ssl_req, sizeof(ssl_req))) return;
        char yes = 'S';
        if (!sock_send_all(cli, &yes, 1)) return;
        sock_drain_some(cli, 2048);   /* ClientHello */
        break;
    }
    case MOCK_MYSQL: {
        /* Le serveur parle en premier : Initial Handshake, frame = len u24
         * LE + seq. Puis le client envoie SSLRequest + ClientHello : on
         * draine et on coupe. */
        size_t plen = sizeof(k_mysql_handshake);
        uint8_t hdr[4] = {
            (uint8_t)(plen & 0xFF),
            (uint8_t)((plen >> 8) & 0xFF),
            (uint8_t)((plen >> 16) & 0xFF),
            0x00
        };
        if (!sock_send_all(cli, hdr, 4)) return;
        if (!sock_send_all(cli, k_mysql_handshake, plen)) return;
        sock_drain_some(cli, 2048);   /* SSLRequest + ClientHello */
        break;
    }
    case MOCK_MSSQL: {
        /* Le client envoie un PreLogin (TDS 0x12) ; on lit son header pour
         * drainer le paquet, puis on repond un PreLogin serveur ENCRYPT_ON
         * (le client decide alors de monter le TLS), puis on draine son
         * flight TLS et on coupe. */
        uint8_t hdr[TDS_HEADER_SIZE];
        if (!sock_recv_exact(cli, hdr, TDS_HEADER_SIZE)) return;
        uint16_t tot = (uint16_t)((hdr[2] << 8) | hdr[3]);  /* length BE */
        if (tot > TDS_HEADER_SIZE) {
            size_t rest = (size_t)tot - TDS_HEADER_SIZE;
            char tmp[4096];
            while (rest > 0) {
                size_t chunk = rest > sizeof(tmp) ? sizeof(tmp) : rest;
                if (!sock_recv_exact(cli, tmp, chunk)) return;
                rest -= chunk;
            }
        }
        OwlLeBuffer pl; owl_le_buffer_init(&pl, 64);
        OwlTdsPreloginRequest req;
        memset(&req, 0, sizeof(req));
        req.version_major = 16;
        req.encryption    = TDS_ENCRYPT_ON;
        req.instance      = NULL;
        if (!owl_tds_prelogin_pack(&pl, &req)) { owl_le_buffer_free(&pl); return; }
        uint8_t rhdr[TDS_HEADER_SIZE];
        owl_tds_packet_write_header(rhdr, TDS_PKT_TABULAR_RESULT, TDS_STATUS_EOM,
                                    (uint16_t)(TDS_HEADER_SIZE + pl.length), 0);
        bool ok = sock_send_all(cli, rhdr, TDS_HEADER_SIZE)
               && sock_send_all(cli, pl.data, pl.length);
        owl_le_buffer_free(&pl);
        if (!ok) return;
        sock_drain_some(cli, 4096);   /* flight TLS cote client */
        break;
    }
    }
}

#ifdef _WIN32
static DWORD WINAPI mock_thread_fn(LPVOID arg) {
#else
static void* mock_thread_fn(void* arg) {
#endif
    TlsRejectMock* m = (TlsRejectMock*)arg;
    mock_socket_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == MOCK_BADSOCK) goto done;

    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons(0);
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) { MOCK_CLOSESOCKET(srv); goto done; }

    socklen_t alen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &alen) != 0) { MOCK_CLOSESOCKET(srv); goto done; }
    m->port  = ntohs(addr.sin_port);
    if (listen(srv, 1) != 0) { MOCK_CLOSESOCKET(srv); goto done; }
    m->ready = 1;

    mock_socket_t cli = accept(srv, NULL, NULL);
    MOCK_CLOSESOCKET(srv);
    if (cli == MOCK_BADSOCK) goto done;
    serve_client(m, cli);
#ifdef _WIN32
    shutdown(cli, SD_BOTH);
#else
    shutdown(cli, SHUT_RDWR);
#endif
    MOCK_CLOSESOCKET(cli);
done:
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static bool mock_start(TlsRejectMock* m, MockKind kind) {
    memset(m, 0, sizeof(*m));
    m->kind = kind;
#ifdef _WIN32
    m->thread = CreateThread(NULL, 0, mock_thread_fn, m, 0, NULL);
    if (m->thread == NULL) return false;
#else
    if (pthread_create(&m->thread, NULL, mock_thread_fn, m) != 0) return false;
#endif
    int waited = 0;
    while (!m->ready && waited < 2000) {
#ifdef _WIN32
        Sleep(5);
#else
        usleep(5000);
#endif
        waited += 5;
    }
    return m->ready != 0;
}

static void mock_join_free(TlsRejectMock* m) {
#ifdef _WIN32
    WaitForSingleObject(m->thread, 3000);
    CloseHandle(m->thread);
#else
    pthread_join(m->thread, NULL);
#endif
}

/* ================================================================
 * Scenarios : N echecs de handshake par backend
 * ================================================================ */

#define LEAK_ITERS 8

static void test_postgres_handshake_leak(void) {
    for (int i = 0; i < LEAK_ITERS; i++) {
        TlsRejectMock m;
        if (!mock_start(&m, MOCK_PG)) { LEAK_CHECK(false, "pg: mock start"); return; }

        OwlPostgresConn c;
        owl_postgres_conn_init(&c);
        bool ok = owl_postgres_conn_open(&c, "127.0.0.1", m.port, "u", "p", "db",
                                         OWL_SQL_TLS_VERIFIE_COMPLET, g_ca_path);
        /* Le handshake DOIT echouer (serveur coupe pendant le TLS). */
        if (i == 0) LEAK_CHECK(!ok, "pg: open echoue (handshake coupe)");
        /* TEMOIN DE FUITE : la chaine de CA doit avoir ete liberee par le
         * chemin d'echec. owl_tcp_close (bug) la laisse a true. */
        LEAK_CHECK(c.tls.extra_ca_loaded == false,
                   "pg: extra_ca libere sur echec handshake (pas owl_tcp_close)");
        /* Fermeture normale : ne doit pas doubler-liberer / crasher. */
        owl_postgres_conn_close(&c);
        LEAK_CHECK(c.tls.extra_ca_loaded == false, "pg: close idempotent");

        mock_join_free(&m);
    }
}

static void test_mysql_handshake_leak(void) {
    for (int i = 0; i < LEAK_ITERS; i++) {
        TlsRejectMock m;
        if (!mock_start(&m, MOCK_MYSQL)) { LEAK_CHECK(false, "mysql: mock start"); return; }

        OwlMysqlConn c;
        owl_mysql_conn_init(&c);
        bool ok = owl_mysql_conn_open(&c, "127.0.0.1", m.port, "u", "p", "db",
                                      OWL_SQL_TLS_VERIFIE_COMPLET, g_ca_path);
        if (i == 0) LEAK_CHECK(!ok, "mysql: open echoue (handshake coupe)");
        LEAK_CHECK(c.tls.extra_ca_loaded == false,
                   "mysql: extra_ca libere sur echec handshake (pas owl_tcp_close)");
        owl_mysql_conn_close(&c);
        LEAK_CHECK(c.tls.extra_ca_loaded == false, "mysql: close idempotent");

        mock_join_free(&m);
    }
}

static void test_mssql_handshake_leak(void) {
    for (int i = 0; i < LEAK_ITERS; i++) {
        TlsRejectMock m;
        if (!mock_start(&m, MOCK_MSSQL)) { LEAK_CHECK(false, "mssql: mock start"); return; }

        OwlMssqlConn c;
        owl_mssql_conn_init(&c);
        bool ok = owl_mssql_conn_open(&c, "127.0.0.1", m.port, "u", "p", "db",
                                      OWL_SQL_TLS_VERIFIE_COMPLET, g_ca_path, 2000);
        if (i == 0) LEAK_CHECK(!ok, "mssql: open echoue (handshake coupe)");
        /* TEMOINS DE FUITE : teardown inconditionnel du chemin d'echec. */
        LEAK_CHECK(c.extra_ca_loaded == false,
                   "mssql: extra_ca libere sur echec handshake");
        LEAK_CHECK(c.bio.recv_buf == NULL,
                   "mssql: buffers BIO liberes sur echec handshake");
        owl_mssql_conn_close(&c);
        LEAK_CHECK(c.bio.recv_buf == NULL, "mssql: close idempotent (pas de double free)");

        mock_join_free(&m);
    }
}

int sql_tls_handshake_leak_self_test_run(void) {
    g_pass = 0;
    g_fail = 0;

    if (!owl_tcp_global_init()) {
        fprintf(stderr, "  FAIL: tcp global init\n");
        return 1;
    }
    if (!write_temp_ca()) {
        fprintf(stderr, "  FAIL: ecriture CA temporaire (%s)\n", g_ca_path);
        return 1;
    }

    test_postgres_handshake_leak();
    test_mysql_handshake_leak();
    test_mssql_handshake_leak();

    remove(g_ca_path);

    printf("sql_tls_handshake_leak self-test: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail;
}
