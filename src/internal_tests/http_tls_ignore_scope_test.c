// SPDX-License-Identifier: AGPL-3.0-only
/* http_tls_ignore_scope_test.c —  (finding F11).
 *
 * Prouve que les bits « cibles » de httpRequete..IgnoreErreur ne desactivent
 * QUE leur portee nommee, et jamais toute la validation TLS :
 *
 *   httpIgnoreCertificatInvalide     (1)  = opt-out TOTAL legitime (VERIFY_NONE)
 *   httpIgnoreNomCertificatInvalide  (2)  = seul le CN/hostname est tolere
 *   httpIgnoreCertificatExpire       (4)  = seule la date est toleree
 *   httpIgnoreRevocation             (64) = no-op (mbedTLS ne verifie pas la
 *                                           revocation par defaut) : NE DOIT PAS
 *                                           eteindre la validation chaine+hostname
 *
 * Avant le fix, les quatre bits collapsaient en verify_tls=0 -> VERIFY_NONE :
 * un seul bit « cible » (hostname, expiry, revocation) tuait TOUTE la
 * verification (chaine + hostname). C'est le defaut MEDIUM corrige ici.
 *
 * Pourquoi un test C et pas le harnais CLI : le harnais boite-noire
 * (tests/cli/) ne sait pas faire de TLS. Ici on dresse de vrais serveurs TLS
 * en memoire (certificats auto-signes generes a la volee, meme recette que
 * http_redirect_credentials_test.c). Le client sous test est la vraie native
 * HTTPEnvoie, jamais mockee, pilotee via la VM.
 *
 * METHODE :
 *
 *   F1 — CA NON FIABLE (cert auto-signe jamais ajoute au magasin de confiance).
 *        Coeur securite : la chaine est non fiable (BADCERT_NOT_TRUSTED).
 *          - aucun bit / bit 2 / bit 4 / bit 64 : handshake REJETE (la chaine
 *            reste non fiable, les bits cibles n'y touchent pas).
 *          - bit 1 seul : handshake ACCEPTE (opt-out total).
 *
 *   F2 — CA FIABLE + CN qui ne matche pas (cert ajoute au magasin, CN != host).
 *        Seul BADCERT_CN_MISMATCH est pose.
 *          - aucun bit / bit 4 / bit 64 : REJETE (le mismatch de nom subsiste).
 *          - bit 2 : ACCEPTE (seul le nom est tolere ; chaine fiable).
 *          - bit 1 : ACCEPTE (opt-out total).
 *
 *   F3 — CA FIABLE + cert EXPIRE (cert ajoute au magasin, SAN IP = host, dates
 *        dans le passe). Seul BADCERT_EXPIRED est pose.
 *          - aucun bit / bit 2 / bit 64 : REJETE (l'expiration subsiste).
 *          - bit 4 : ACCEPTE (seule la date est toleree ; chaine fiable).
 *          - bit 1 : ACCEPTE (opt-out total).
 *
 * F2 et F3 ensemble prouvent la GRANULARITE : le bit 2 efface le mismatch de
 * nom et RIEN d'autre (il echoue sur l'expiration en F3) ; le bit 4 efface
 * l'expiration et RIEN d'autre (il echoue sur le mismatch en F2). Le bit 64
 * n'efface jamais rien. F1 prouve que, dans tous les cas, une chaine non
 * fiable reste rejetee sauf opt-out explicite (bit 1).
 *
 * Execute via `owl --self-test-net` (cf. main.c), sous vm_init : HTTPEnvoie est
 * static dans stdlib_http.c, la seule porte reelle est la native. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "../vm.h"
#include "../http_server.h"
#include "../http_exec.h"
#include "../net_tcp_server.h"
#include "../net_tls_server.h"
#include "fixture_unique.h"

#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/pk.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/x509.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <io.h>
  #define owl_dup    _dup
  #define owl_dup2   _dup2
  #define owl_close  _close
  #define owl_fileno _fileno
  #define owl_unlink _unlink
  #define owl_open   _open
  #ifndef O_BINARY
    #define O_BINARY _O_BINARY
  #endif
#else
  #include <unistd.h>
  #define owl_dup    dup
  #define owl_dup2   dup2
  #define owl_close  close
  #define owl_fileno fileno
  #define owl_unlink unlink
  #define owl_open   open
  #ifndef O_BINARY
    #define O_BINARY 0
  #endif
#endif

/* Hook de test expose par stdlib_http.c : ajoute un certificat PEM au magasin
 * de confiance du client HTTP (g_cacert est static). Rend un cert auto-signe
 * de test « fiable » pour exercer positivement la relaxation granulaire
 * (mismatch de nom, expiration) sans fuiter un vrai CA. Retourne 0 si ok. */
extern int owl_http_tls_test_trust_ca(const char* pem_z);

/* ================================================================
 * Comptage
 * ================================================================ */

#define NB_FAMILLES 3

static int g_pass[NB_FAMILLES];
static int g_fail[NB_FAMILLES];
static int g_famille = 0;

static void compte(int ok, const char* label, int ligne) {
    int f = (g_famille >= 0 && g_famille < NB_FAMILLES) ? g_famille : 0;
    if (ok) g_pass[f]++;
    else { g_fail[f]++; fprintf(stderr, "  FAIL F%d [%s] (ligne %d)\n", f + 1, label, ligne); }
}

#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* ================================================================
 * Materiel TLS : certificats auto-signes generes en memoire.
 * ================================================================ */

/* Genere un certificat auto-signe. cn = sujet/emetteur. not_before/not_after
 * au format "AAAAMMJJHHMMSS". ip_san != NULL => ajoute un SAN iPAddress (4
 * octets) pour que la verification du nom matche une connexion a cette IP. */
static bool genere_cert(const char* cn, const char* not_before,
                        const char* not_after, const unsigned char* ip_san,
                        char* cert_pem, size_t cert_cap,
                        char* cle_pem, size_t cle_cap) {
    mbedtls_entropy_context  ent;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_pk_context       cle;
    mbedtls_x509write_cert   crt;
    unsigned char            serie[1] = { 1 };
    char                     dn[128];
    bool                     ok = false;

    mbedtls_entropy_init(&ent);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_pk_init(&cle);
    mbedtls_x509write_crt_init(&crt);

    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent,
                              (const unsigned char*)"owl-tls-scope", 13) != 0) goto fin;
    if (mbedtls_pk_setup(&cle, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) goto fin;
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(cle),
                            mbedtls_ctr_drbg_random, &drbg) != 0) goto fin;
    if (mbedtls_pk_write_key_pem(&cle, (unsigned char*)cle_pem, cle_cap) != 0) goto fin;

    snprintf(dn, sizeof(dn), "CN=%s", cn);
    mbedtls_x509write_crt_set_subject_key(&crt, &cle);
    mbedtls_x509write_crt_set_issuer_key(&crt, &cle);
    if (mbedtls_x509write_crt_set_subject_name(&crt, dn) != 0) goto fin;
    if (mbedtls_x509write_crt_set_issuer_name(&crt, dn) != 0) goto fin;
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    if (mbedtls_x509write_crt_set_serial_raw(&crt, serie, sizeof(serie)) != 0) goto fin;
    if (mbedtls_x509write_crt_set_validity(&crt, not_before, not_after) != 0) goto fin;
    if (mbedtls_x509write_crt_set_basic_constraints(&crt, 1, -1) != 0) goto fin;

    if (ip_san) {
        mbedtls_x509_san_list san;
        memset(&san, 0, sizeof(san));
        san.node.type = MBEDTLS_X509_SAN_IP_ADDRESS;
        san.node.san.unstructured_name.p   = (unsigned char*)ip_san;
        san.node.san.unstructured_name.len = 4;
        san.next = NULL;
        if (mbedtls_x509write_crt_set_subject_alternative_name(&crt, &san) != 0) goto fin;
    }

    if (mbedtls_x509write_crt_pem(&crt, (unsigned char*)cert_pem, cert_cap,
                                  mbedtls_ctr_drbg_random, &drbg) != 0) goto fin;
    ok = true;
fin:
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&cle);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&ent);
    return ok;
}

/* ================================================================
 * Serveur TLS : repond 200 "OK-TLS" a tout chemin.
 * ================================================================ */

static OwlHttpRep* handler_ok(const OwlHttpRequete* req, void* user) {
    (void)req; (void)user;
    return owl_http_rep_cree_tampon(200, "text/plain", "OK-TLS", 6);
}

typedef struct {
    OwlTcpListener           l;
    OwlTcpPool*              pool;
    OwlTlsServeurMateriel*   materiel;
    OwlHttpServeurConfig     cfg;
    int                      port;
} ServeurTls;

static int serveur_demarre(ServeurTls* s, const char* cert_pem, const char* cle_pem) {
    char err[256] = {0};
    memset(s, 0, sizeof(*s));
    s->materiel = owl_tls_serveur_materiel_cree(cert_pem, cle_pem, err, sizeof(err));
    if (!s->materiel) { fprintf(stderr, "  materiel TLS refuse : %s\n", err); return 0; }

    owl_http_serveur_config_defaut(&s->cfg);
    s->cfg.handler_rep = handler_ok;
    if (!owl_tcp_listener_ouvre(&s->l, "127.0.0.1", 0, 8, false)) return 0;
    s->port = owl_tcp_listener_port(&s->l);

    OwlTcpPoolConfig pc;
    owl_tcp_pool_config_defaut(&pc);
    pc.nb_workers     = 2;
    pc.connexions_max = 2;
    pc.tls            = s->materiel;
    pc.tls_handshake_timeout_ms = 5000;
    s->pool = owl_http_serveur_pool_demarre(&s->l, &s->cfg, &pc);
    return s->pool != NULL;
}

static void serveur_arrete(ServeurTls* s) {
    if (s->pool) { owl_tcp_pool_arrete(s->pool); s->pool = NULL; }
    owl_tcp_listener_ferme(&s->l);
    if (s->materiel) { owl_tls_serveur_materiel_libere(s->materiel); s->materiel = NULL; }
}

/* ================================================================
 * Client sous test : HTTPEnvoie via la VM, statut lu sur stdout capture.
 * ================================================================ */

static char g_out[16 * 1024];

static void client_envoie(int port, const char* ignore_expr) {
    char TMP[128];
    fixture_unique(TMP, sizeof(TMP), "_owl_tls_scope_", ".tmp");
    g_out[0] = '\0';

    char src[640];
    snprintf(src, sizeof(src),
        "HTTPParametre(httpParamReinitialise, 0)\n"
        "q est un httpRequete\n"
        "q..URL = \"https://127.0.0.1:%d/\"\n"
        "q..IgnoreErreur = %s\n"
        "rep est un httpReponse = HTTPEnvoie(q)\n"
        "Trace(\"STATUT=\" + HTTPDernierStatut())\n"
        "Trace(\"CORPS=[\" + rep..Contenu + \"]\")\n",
        port, ignore_expr);

    fflush(stdout);
    int saved_fd = owl_dup(owl_fileno(stdout));
    if (saved_fd < 0) return;
    int tmp_fd = owl_open(TMP, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0644);
    if (tmp_fd < 0) { owl_close(saved_fd); return; }
    if (owl_dup2(tmp_fd, owl_fileno(stdout)) < 0) {
        owl_close(tmp_fd); owl_close(saved_fd); return;
    }
    owl_close(tmp_fd);

    vm_interpret(src);
    fflush(stdout);

    owl_dup2(saved_fd, owl_fileno(stdout));
    owl_close(saved_fd);

    FILE* r = fopen(TMP, "rb");
    if (r) {
        size_t n = fread(g_out, 1, sizeof(g_out) - 1, r);
        g_out[n] = '\0';
        fclose(r);
    }
    owl_unlink(TMP);
}

static int lit_statut(void) {
    const char* p = strstr(g_out, "STATUT=");
    if (!p) return -1;
    return atoi(p + 7);
}

/* handshake accepte (le serveur a repondu 200 "OK-TLS") */
static int tls_accepte(void) {
    return lit_statut() == 200 && strstr(g_out, "OK-TLS") != NULL;
}
/* handshake rejete (le serveur n'a jamais repondu : statut non 200) */
static int tls_rejete(void) {
    return lit_statut() != 200;
}

/* ================================================================
 * F1 — CA NON FIABLE : seul le bit 1 accepte.
 * ================================================================ */

static void famille_f1(int port) {
    g_famille = 0;

    client_envoie(port, "0");
    CHECK(tls_rejete(), "f1_aucun_bit_chaine_non_fiable_rejetee");

    client_envoie(port, "httpIgnoreRevocation");
    CHECK(tls_rejete(), "f1_bit64_revocation_ne_desactive_pas_la_validation");

    client_envoie(port, "httpIgnoreNomCertificatInvalide");
    CHECK(tls_rejete(), "f1_bit2_hostname_ne_desactive_pas_la_chaine");

    client_envoie(port, "httpIgnoreCertificatExpire");
    CHECK(tls_rejete(), "f1_bit4_expiry_ne_desactive_pas_la_chaine");

    /* Seul l'opt-out total accepte une chaine non fiable. */
    client_envoie(port, "httpIgnoreCertificatInvalide");
    CHECK(tls_accepte(), "f1_bit1_optout_total_accepte");
}

/* ================================================================
 * F2 — CA FIABLE + CN mismatch : seul le bit 2 (+ bit 1) accepte.
 * ================================================================ */

static void famille_f2(int port) {
    g_famille = 1;

    client_envoie(port, "0");
    CHECK(tls_rejete(), "f2_aucun_bit_mismatch_nom_rejete");

    client_envoie(port, "httpIgnoreCertificatExpire");
    CHECK(tls_rejete(), "f2_bit4_expiry_ne_tolere_pas_le_mismatch_nom");

    client_envoie(port, "httpIgnoreRevocation");
    CHECK(tls_rejete(), "f2_bit64_revocation_ne_tolere_pas_le_mismatch_nom");

    client_envoie(port, "httpIgnoreNomCertificatInvalide");
    CHECK(tls_accepte(), "f2_bit2_tolere_le_mismatch_nom_chaine_fiable");

    client_envoie(port, "httpIgnoreCertificatInvalide");
    CHECK(tls_accepte(), "f2_bit1_optout_total_accepte");
}

/* ================================================================
 * F3 — CA FIABLE + cert EXPIRE (SAN IP matche) : seul le bit 4 (+ bit 1) accepte.
 * ================================================================ */

static void famille_f3(int port) {
    g_famille = 2;

    client_envoie(port, "0");
    CHECK(tls_rejete(), "f3_aucun_bit_cert_expire_rejete");

    client_envoie(port, "httpIgnoreNomCertificatInvalide");
    CHECK(tls_rejete(), "f3_bit2_hostname_ne_tolere_pas_l_expiration");

    client_envoie(port, "httpIgnoreRevocation");
    CHECK(tls_rejete(), "f3_bit64_revocation_ne_tolere_pas_l_expiration");

    client_envoie(port, "httpIgnoreCertificatExpire");
    CHECK(tls_accepte(), "f3_bit4_tolere_l_expiration_chaine_fiable");

    client_envoie(port, "httpIgnoreCertificatInvalide");
    CHECK(tls_accepte(), "f3_bit1_optout_total_accepte");
}

/* ================================================================
 * Point d'entree
 * ================================================================ */

int http_tls_ignore_scope_self_test_run(void) {
    printf("== TLS : portee des bits IgnoreErreur (fix/2808, F11) ==\n");

    memset(g_pass, 0, sizeof(g_pass));
    memset(g_fail, 0, sizeof(g_fail));

#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    static char cert_u[4096], cle_u[2048];   /* F1 : non fiable, CN=localhost  */
    static char cert_n[4096], cle_n[2048];   /* F2 : CN mismatch, fiable       */
    static char cert_e[4096], cle_e[2048];   /* F3 : expire, SAN IP, fiable    */
    const unsigned char ip_local[4] = { 127, 0, 0, 1 };

    int ok_mat =
        genere_cert("localhost", "20250101000000", "20350101000000", NULL,
                    cert_u, sizeof(cert_u), cle_u, sizeof(cle_u)) &&
        genere_cert("nom-qui-ne-matche-pas.invalid", "20250101000000",
                    "20350101000000", NULL,
                    cert_n, sizeof(cert_n), cle_n, sizeof(cle_n)) &&
        genere_cert("127.0.0.1", "20200101000000", "20210101000000", ip_local,
                    cert_e, sizeof(cert_e), cle_e, sizeof(cle_e));

    if (!ok_mat) {
        g_famille = 0;
        CHECK(0, "certificats_de_test_generes");
        printf("   TOTAL TLS ignore-scope : 0/1\n");
        return 1;
    }

    /* F2 et F3 exigent une chaine FIABLE : on ajoute leurs certs au magasin de
     * confiance du client. F1 ne l'ajoute jamais (chaine non fiable voulue). */
    if (owl_http_tls_test_trust_ca(cert_n) != 0 ||
        owl_http_tls_test_trust_ca(cert_e) != 0) {
        g_famille = 0;
        CHECK(0, "ajout_ca_fiable_au_client");
        printf("   TOTAL TLS ignore-scope : 0/1\n");
        return 1;
    }

    ServeurTls su, sn, se;
    if (!serveur_demarre(&su, cert_u, cle_u)) {
        g_famille = 0; CHECK(0, "serveur_f1_demarre");
        printf("   TOTAL TLS ignore-scope : 0/1\n"); return 1;
    }
    if (!serveur_demarre(&sn, cert_n, cle_n)) {
        serveur_arrete(&su);
        g_famille = 1; CHECK(0, "serveur_f2_demarre");
        printf("   TOTAL TLS ignore-scope : 0/1\n"); return 1;
    }
    if (!serveur_demarre(&se, cert_e, cle_e)) {
        serveur_arrete(&su); serveur_arrete(&sn);
        g_famille = 2; CHECK(0, "serveur_f3_demarre");
        printf("   TOTAL TLS ignore-scope : 0/1\n"); return 1;
    }

    famille_f1(su.port);
    famille_f2(sn.port);
    famille_f3(se.port);

    serveur_arrete(&su);
    serveur_arrete(&sn);
    serveur_arrete(&se);

    int tp = 0, tf = 0;
    for (int i = 0; i < NB_FAMILLES; i++) { tp += g_pass[i]; tf += g_fail[i]; }

    printf("   f1 CA non fiable          : %d/%d\n", g_pass[0], g_pass[0] + g_fail[0]);
    printf("   f2 CA fiable + CN mismatch: %d/%d\n", g_pass[1], g_pass[1] + g_fail[1]);
    printf("   f3 CA fiable + expire     : %d/%d\n", g_pass[2], g_pass[2] + g_fail[2]);
    printf("   TOTAL TLS ignore-scope : %d/%d\n", tp, tp + tf);
    return tf;
}
