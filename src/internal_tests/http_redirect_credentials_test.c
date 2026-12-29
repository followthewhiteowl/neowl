// SPDX-License-Identifier: AGPL-3.0-only
/* http_redirect_credentials_test.c —  (findings F5+F18).
 *
 * Prouve que le client HTTP ne REJOUE PAS les credentials (Authorization)
 * sur une redirection qui CHANGE D'ORIGINE, et en particulier sur un
 * downgrade HTTPS->HTTP : le secret pose pour la premiere origine ne doit
 * jamais repartir en clair vers une autre.
 *
 * Pourquoi un test C et pas le harnais CLI : le cas F18 exige un PREMIER
 * saut en HTTPS. Le harnais boite-noire (tests/cli/) ne sait pas faire de
 * TLS ; ici on dresse un vrai serveur TLS en memoire (certificat auto-signe
 * genere a la volee, meme materiel que http_tls_test.c) comme ORIGINE, et
 * un serveur HTTP en clair comme CIBLE du downgrade. Le client sous test est
 * la vraie native HTTPEnvoie, jamais mockee, pilotee via la VM.
 *
 * METHODE (heritee de http_jar_redirect_test.c) :
 *
 *  - ON ASSERTE SUR CE QUE LE PAIR A RECU. Chaque serveur enregistre
 *    l'en-tete Authorization qu'il a reellement lu : c'est la seule preuve
 *    de ce que le client a mis sur le fil, pas ce qu'il pretend avoir
 *    envoye.
 *  - CONTROLE POSITIF D'ABORD. Un « le secret n'a pas fuite » serait vrai
 *    sur un client qui n'envoie jamais rien. On prouve donc, dans la MEME
 *    requete, que le secret EST present au 1er saut (meme origine que la
 *    requete) avant de constater son absence au 2e (autre origine).
 *  - LE TEMOIN SAME-ORIGINE. Une redirection HTTPS->HTTPS qui reste sur la
 *    meme origine (chemin relatif) CONSERVE le secret : le strip est scope a
 *    l'origine, il ne doit pas assecher les flux legitimes multi-sauts.
 *
 * FAMILLES :
 *   F1 downgrade HTTPS->HTTP cross-origine SUIVI (bit httpIgnoreRenvoiHTTP
 *      pose) : la redirection part, mais les credentials sont stripes
 *   F2 downgrade HTTPS->HTTP REFUSE par defaut (bit absent) : la cible en
 *      clair n'est jamais atteinte
 *   F3 temoin HTTPS->HTTPS same-origine     : credentials conserves
 *
 * Execute via `owl --self-test-net` (cf. main.c), sous vm_init : HTTPEnvoie
 * et la boucle de redirection (do_http_request_with_redirects) sont static
 * dans stdlib_http.c, la seule porte reelle est la native. */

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

#ifdef _WIN32
  #include <winsock2.h>
  #include <io.h>
  #define owl_dup    _dup
  #define owl_dup2   _dup2
  #define owl_close  _close
  #define owl_fileno _fileno
  #define owl_unlink _unlink
  #define owl_open   _open
  #define OWL_STRCASECMP _stricmp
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
  #define OWL_STRCASECMP strcasecmp
  #ifndef O_BINARY
    #define O_BINARY 0
  #endif
#endif

/* ================================================================
 * Comptage
 * ================================================================ */

#define RC_NB_FAMILLES 3

static int g_pass[RC_NB_FAMILLES];
static int g_fail[RC_NB_FAMILLES];
static int g_famille = 0;

static void compte(int ok, const char* label, int ligne) {
    int f = (g_famille >= 0 && g_famille < RC_NB_FAMILLES) ? g_famille : 0;
    if (ok) g_pass[f]++;
    else { g_fail[f]++; fprintf(stderr, "  FAIL F%d [%s] (ligne %d)\n", f + 1, label, ligne); }
}

#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* ================================================================
 * Materiel TLS : certificat auto-signe genere en memoire
 * (meme recette que http_tls_test.c — pas de fixture disque, pas
 * d'openssl dans la chaine)
 * ================================================================ */

static char g_cert_pem[4096];
static char g_cle_pem[2048];

static bool genere_cert_autosigne(void) {
    mbedtls_entropy_context  ent;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_pk_context       cle;
    mbedtls_x509write_cert   crt;
    unsigned char            serie[1] = { 1 };
    bool                     ok = false;

    mbedtls_entropy_init(&ent);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_pk_init(&cle);
    mbedtls_x509write_crt_init(&crt);

    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent,
                              (const unsigned char*)"owl-redir-test", 14) != 0) goto fin;
    if (mbedtls_pk_setup(&cle, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) goto fin;
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(cle),
                            mbedtls_ctr_drbg_random, &drbg) != 0) goto fin;
    if (mbedtls_pk_write_key_pem(&cle, (unsigned char*)g_cle_pem,
                                 sizeof(g_cle_pem)) != 0) goto fin;

    mbedtls_x509write_crt_set_subject_key(&crt, &cle);
    mbedtls_x509write_crt_set_issuer_key(&crt, &cle);
    if (mbedtls_x509write_crt_set_subject_name(&crt, "CN=localhost") != 0) goto fin;
    if (mbedtls_x509write_crt_set_issuer_name(&crt, "CN=localhost") != 0) goto fin;
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    if (mbedtls_x509write_crt_set_serial_raw(&crt, serie, sizeof(serie)) != 0) goto fin;
    if (mbedtls_x509write_crt_set_validity(&crt, "20250101000000",
                                           "20350101000000") != 0) goto fin;
    if (mbedtls_x509write_crt_set_basic_constraints(&crt, 1, -1) != 0) goto fin;
    if (mbedtls_x509write_crt_pem(&crt, (unsigned char*)g_cert_pem, sizeof(g_cert_pem),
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
 * Enregistreurs d'Authorization : ce que CHAQUE serveur a recu sur le
 * fil. Ecrits par un thread worker du pool, lus par le thread principal
 * APRES que HTTPEnvoie (synchrone) soit revenu — la fin de l'echange
 * etablit le happens-before (meme discipline que http_tls_test.c sur les
 * compteurs de pool).
 * ================================================================ */

static char g_origine_cross_auth[512];    /* 1er saut (HTTPS), scenario downgrade */
static char g_cible_auth[512];            /* 2e saut (HTTP clair), scenario downgrade */
static char g_origine_same_depart_auth[512];  /* 1er saut (HTTPS), scenario temoin */
static char g_origine_same_arrivee_auth[512]; /* 2e saut (HTTPS same-origin), temoin */
static int  g_cible_port = 0;

static void raz_enregistreurs(void) {
    g_origine_cross_auth[0] = '\0';
    g_cible_auth[0] = '\0';
    g_origine_same_depart_auth[0] = '\0';
    g_origine_same_arrivee_auth[0] = '\0';
}

static void entete_valeur(const OwlHttpRequete* req, const char* nom,
                          char* dst, size_t cap) {
    dst[0] = '\0';
    for (size_t i = 0; i < req->nb_entetes; i++) {
        if (req->entetes[i].nom && OWL_STRCASECMP(req->entetes[i].nom, nom) == 0) {
            const char* v = req->entetes[i].valeur ? req->entetes[i].valeur : "";
            snprintf(dst, cap, "%s", v);
            return;
        }
    }
}

static int chemin_est(const OwlHttpRequete* req, const char* prefixe) {
    const char* c = req->chemin ? req->chemin : "";
    size_t n = strlen(prefixe);
    return strncmp(c, prefixe, n) == 0 &&
           (c[n] == '\0' || c[n] == '?' || c[n] == '/');
}

/* ================================================================
 * Handlers de serveur (threads workers du pool). Un seul etat global
 * mutable : les enregistreurs d'Authorization, poses une fois par
 * scenario et lus apres coup.
 * ================================================================ */

/* ORIGINE (HTTPS). Route par chemin :
 *   /cross   -> enregistre l'auth du 1er saut, 302 vers la CIBLE en clair
 *   /same    -> enregistre l'auth du 1er saut, 302 relatif (meme origine)
 *   /arrivee -> enregistre l'auth du 2e saut same-origine, 200 */
static OwlHttpRep* handler_origine(const OwlHttpRequete* req, void* user) {
    (void)user;
    if (chemin_est(req, "/cross")) {
        entete_valeur(req, "Authorization", g_origine_cross_auth,
                      sizeof(g_origine_cross_auth));
        char loc[128];
        snprintf(loc, sizeof(loc), "http://127.0.0.1:%d/echo", g_cible_port);
        OwlHttpRep* r = owl_http_rep_cree_tampon(302, "text/plain", "", 0);
        if (r) owl_http_rep_ajoute_entete(r, "Location", loc);
        return r;
    }
    if (chemin_est(req, "/same")) {
        entete_valeur(req, "Authorization", g_origine_same_depart_auth,
                      sizeof(g_origine_same_depart_auth));
        OwlHttpRep* r = owl_http_rep_cree_tampon(302, "text/plain", "", 0);
        if (r) owl_http_rep_ajoute_entete(r, "Location", "/arrivee");
        return r;
    }
    if (chemin_est(req, "/arrivee")) {
        entete_valeur(req, "Authorization", g_origine_same_arrivee_auth,
                      sizeof(g_origine_same_arrivee_auth));
        return owl_http_rep_cree_tampon(200, "text/plain", "ARR", 3);
    }
    return owl_http_rep_cree_tampon(404, "text/plain", "", 0);
}

/* CIBLE (HTTP clair). /echo enregistre l'auth recu et rend 200. */
static OwlHttpRep* handler_cible(const OwlHttpRequete* req, void* user) {
    (void)user;
    entete_valeur(req, "Authorization", g_cible_auth, sizeof(g_cible_auth));
    return owl_http_rep_cree_tampon(200, "text/plain", "ECHO", 4);
}

/* ================================================================
 * Capture stdout autour d'un vm_interpret (client sous test)
 * ================================================================ */

static char g_out[32 * 1024];

/* ignore_expr : expression OWL posee dans q..IgnoreErreur. On y met toujours
 * httpIgnoreCertificatInvalide (accepte le certificat auto-signe du serveur de
 * test, sinon le 1er saut HTTPS echoue), eventuellement combine au bit
 * httpIgnoreRenvoiHTTP pour reautoriser le downgrade HTTPS->HTTP (bloque par
 * defaut). */
static void client_envoie(const char* url, const char* jeton,
                          const char* ignore_expr) {
    char TMP[128];
    fixture_unique(TMP, sizeof(TMP), "_owl_redir_cred_", ".tmp");
    g_out[0] = '\0';

    char src[896];
    snprintf(src, sizeof(src),
        "HTTPParametre(httpParamReinitialise, 0)\n"
        "q est un httpRequete\n"
        "q..URL = \"%s\"\n"
        "q..Entete[\"Authorization\"] = \"%s\"\n"
        "q..IgnoreErreur = %s\n"
        "rep est un httpReponse = HTTPEnvoie(q)\n"
        "Trace(\"STATUT=\" + HTTPDernierStatut())\n"
        "Trace(\"CORPS=[\" + rep..Contenu + \"]\")\n",
        url, jeton, ignore_expr);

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

static int corps_contient(const char* motif) {
    const char* p = strstr(g_out, "CORPS=[");
    if (!p) return 0;
    const char* fin = strchr(p, ']');
    if (!fin) return 0;
    /* Recherche bornee au contenu entre crochets. */
    size_t n = (size_t)(fin - (p + 7));
    char buf[2048];
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    memcpy(buf, p + 7, n);
    buf[n] = '\0';
    return strstr(buf, motif) != NULL;
}

/* ================================================================
 * Demarrage des deux serveurs
 * ================================================================ */

static OwlTcpListener g_l_origine, g_l_cible;
static OwlTcpPool *g_pool_origine = NULL, *g_pool_cible = NULL;
static OwlTlsServeurMateriel* g_materiel = NULL;

static OwlHttpServeurConfig g_cfg_origine, g_cfg_cible;

static int demarre_serveurs(void) {
    owl_http_serveur_config_defaut(&g_cfg_origine);
    g_cfg_origine.handler_rep = handler_origine;
    owl_http_serveur_config_defaut(&g_cfg_cible);
    g_cfg_cible.handler_rep = handler_cible;

    if (!owl_tcp_listener_ouvre(&g_l_cible, "127.0.0.1", 0, 8, false)) return 0;
    if (!owl_tcp_listener_ouvre(&g_l_origine, "127.0.0.1", 0, 8, false)) {
        owl_tcp_listener_ferme(&g_l_cible); return 0;
    }
    g_cible_port = owl_tcp_listener_port(&g_l_cible);

    OwlTcpPoolConfig pc;
    owl_tcp_pool_config_defaut(&pc);
    pc.nb_workers     = 2;
    pc.connexions_max = 2;

    /* Cible : HTTP en clair. */
    g_pool_cible = owl_http_serveur_pool_demarre(&g_l_cible, &g_cfg_cible, &pc);

    /* Origine : TLS. */
    OwlTcpPoolConfig pct = pc;
    pct.tls = g_materiel;
    pct.tls_handshake_timeout_ms = 5000;
    g_pool_origine = owl_http_serveur_pool_demarre(&g_l_origine, &g_cfg_origine, &pct);

    return g_pool_cible != NULL && g_pool_origine != NULL;
}

static void arrete_serveurs(void) {
    if (g_pool_origine) { owl_tcp_pool_arrete(g_pool_origine); g_pool_origine = NULL; }
    if (g_pool_cible)   { owl_tcp_pool_arrete(g_pool_cible);   g_pool_cible = NULL; }
    owl_tcp_listener_ferme(&g_l_origine);
    owl_tcp_listener_ferme(&g_l_cible);
}

/* ================================================================
 * F1 — downgrade HTTPS->HTTP cross-origine SUIVI (bit httpIgnoreRenvoiHTTP
 * pose) : le downgrade part, mais les credentials sont stripes.
 * ================================================================ */

static void famille_f1(void) {
    g_famille = 0;
    raz_enregistreurs();

    char url[128];
    snprintf(url, sizeof(url), "https://127.0.0.1:%d/cross",
             owl_tcp_listener_port(&g_l_origine));
    /* On pose httpIgnoreRenvoiHTTP pour REAUTORISER le downgrade (bloque par
     * defaut) : c'est le seul moyen de constater le strip au 2e saut. */
    client_envoie(url, "Bearer SECRET-TOKEN-CROSS",
                  "httpIgnoreCertificatInvalide + httpIgnoreRenvoiHTTP");

    CHECK(lit_statut() == 200, "f1_statut_final_200");
    CHECK(corps_contient("ECHO"), "f1_corps_de_la_cible_en_clair");

    /* CONTROLE POSITIF : le secret EST parti au 1er saut (meme origine que
     * la requete). Sans lui, l'absence au 2e saut serait vraie pour un
     * client qui n'a jamais rien envoye. */
    CHECK(strstr(g_origine_cross_auth, "SECRET-TOKEN-CROSS") != NULL,
          "f1_CONTROLE_POSITIF_secret_present_au_1er_saut_https");

    /* Meme downgrade reautorise, le secret ne doit PAS repartir en clair vers
     * l'autre origine : absence totale de l'en-tete Authorization chez la
     * cible (le strip cross-origine reste independant du blocage downgrade). */
    CHECK(g_cible_auth[0] == '\0',
          "f1_authorization_absent_chez_la_cible_du_downgrade");
    CHECK(strstr(g_cible_auth, "SECRET-TOKEN-CROSS") == NULL,
          "f1_aucun_octet_du_secret_chez_la_cible");
}

/* ================================================================
 * F2 — downgrade HTTPS->HTTP REFUSE par defaut (bit absent) : la cible en
 * clair n'est jamais atteinte, la reponse rendue est la 302 non suivie.
 * ================================================================ */

static void famille_f2(void) {
    g_famille = 1;
    raz_enregistreurs();

    char url[128];
    snprintf(url, sizeof(url), "https://127.0.0.1:%d/cross",
             owl_tcp_listener_port(&g_l_origine));
    /* PAS de httpIgnoreRenvoiHTTP : le blocage par defaut doit s'appliquer. */
    client_envoie(url, "Bearer SECRET-TOKEN-BLOQUE",
                  "httpIgnoreCertificatInvalide");

    /* CONTROLE POSITIF : le 1er saut HTTPS a bien eu lieu (meme origine). */
    CHECK(strstr(g_origine_cross_auth, "SECRET-TOKEN-BLOQUE") != NULL,
          "f2_CONTROLE_POSITIF_1er_saut_https_effectue");

    /* Le downgrade est refuse : la reponse finale est la 302 d'origine, pas le
     * 200 de la cible, et son corps ne contient pas le ECHO de la cible. */
    CHECK(lit_statut() == 302, "f2_statut_302_downgrade_non_suivi");
    CHECK(!corps_contient("ECHO"), "f2_cible_en_clair_jamais_atteinte");

    /* La cible en clair n'a jamais recu de requete : aucun Authorization. */
    CHECK(g_cible_auth[0] == '\0',
          "f2_aucune_requete_chez_la_cible_en_clair");
}

/* ================================================================
 * F3 — temoin HTTPS->HTTPS same-origine : credentials conserves
 * ================================================================ */

static void famille_f3(void) {
    g_famille = 2;
    raz_enregistreurs();

    char url[128];
    snprintf(url, sizeof(url), "https://127.0.0.1:%d/same",
             owl_tcp_listener_port(&g_l_origine));
    client_envoie(url, "Bearer SECRET-TOKEN-SAME",
                  "httpIgnoreCertificatInvalide");

    CHECK(lit_statut() == 200, "f3_statut_final_200");
    CHECK(corps_contient("ARR"), "f3_corps_de_l_arrivee_same_origine");

    CHECK(strstr(g_origine_same_depart_auth, "SECRET-TOKEN-SAME") != NULL,
          "f3_CONTROLE_POSITIF_secret_present_au_1er_saut");

    /* Le saut reste sur la MEME origine (meme host, meme scheme, meme port,
     * chemin relatif) : le secret DOIT suivre. Le strip est scope a
     * l'origine, il n'asseche pas un flux legitime multi-sauts. Ce saut
     * HTTPS->HTTPS n'est pas un downgrade, le blocage par defaut ne joue pas. */
    CHECK(strstr(g_origine_same_arrivee_auth, "SECRET-TOKEN-SAME") != NULL,
          "f3_secret_conserve_sur_saut_same_origine");
}

/* ================================================================
 * Point d'entree
 * ================================================================ */

int http_redirect_credentials_self_test_run(void) {
    printf("== redirection : credentials cross-origine (fix/2807) ==\n");

    memset(g_pass, 0, sizeof(g_pass));
    memset(g_fail, 0, sizeof(g_fail));

#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    if (!genere_cert_autosigne()) {
        g_famille = 0;
        CHECK(0, "certificat_de_test_genere_en_memoire");
        printf("   TOTAL redirection credentials : 0/1\n");
        return 1;
    }
    char err[256] = {0};
    g_materiel = owl_tls_serveur_materiel_cree(g_cert_pem, g_cle_pem, err, sizeof(err));
    if (!g_materiel) {
        g_famille = 0;
        fprintf(stderr, "  materiel TLS refuse : %s\n", err);
        CHECK(0, "materiel_tls_construit");
        printf("   TOTAL redirection credentials : 0/1\n");
        return 1;
    }

    if (!demarre_serveurs()) {
        g_famille = 0;
        CHECK(0, "serveurs_demarres");
        arrete_serveurs();
        owl_tls_serveur_materiel_libere(g_materiel);
        g_materiel = NULL;
        printf("   TOTAL redirection credentials : 0/1\n");
        return 1;
    }

    famille_f1();
    famille_f2();
    famille_f3();

    arrete_serveurs();
    owl_tls_serveur_materiel_libere(g_materiel);
    g_materiel = NULL;

    int tp = 0, tf = 0;
    for (int i = 0; i < RC_NB_FAMILLES; i++) { tp += g_pass[i]; tf += g_fail[i]; }

    printf("   f1 downgrade suivi + strip : %d/%d\n", g_pass[0], g_pass[0] + g_fail[0]);
    printf("   f2 downgrade refuse defaut : %d/%d\n", g_pass[1], g_pass[1] + g_fail[1]);
    printf("   f3 temoin same-origine     : %d/%d\n", g_pass[2], g_pass[2] + g_fail[2]);
    printf("   TOTAL redirection credentials : %d/%d\n", tp, tp + tf);
    return tf;
}
