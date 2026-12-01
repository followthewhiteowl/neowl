// SPDX-License-Identifier: AGPL-3.0-only
/* http_service_flux_test.c — 3e mode d'execution du DSL de service ( P3).
 *
 * Ticket : 
 * Design gele : Piece #1 (3e mode = sous-mode de execute_service_job, ouverture
 * paresseuse au 1er FluxEcrit) + concurrence  (yield cooperatif au push
 * de flux) + statut fige au 1er chunk ( §5).
 *
 * *** DIGUE TEST-FIRST ***
 * Ce fichier definit le contrat AVANT que le branchement flux de
 * execute_service_job (http_exec.c) n'existe. A la pose des tests, les familles
 * F0..F5 sont ROUGES POUR LA BONNE RAISON : sans le 3e mode, une route
 * Flux=fluxSSE tourne comme une route bufferisee (le corps ne streame pas, aucun
 * chunk data: sur le fil, aucun flux_demarre), et FluxEcrit leve « hors d'un
 * flux » puisque le slot ambiant n'est jamais arme cote service.
 *
 * *** HORS BATTERIE PAR DEFAUT JUSQU'AU VERT ***
 * Comme vm_concurrence_famine_test.c et --self-test-net-crash-1723
 * : le point d'entree --self-test-http-service-flux est callable et
 * cablable, mais N'EST PAS ajoute a run_all_checks.sh tant que l'impl (Piece #1)
 * n'a pas rendu ces CHECK verts — sinon `make all` casserait pour tous les
 * agents en parallele. L'implementeur cable la batterie APRES le vert, jamais
 * l'inverse, et ne modifie PAS les assertions (elles sont la digue).
 *
 * Six familles, chacune une PREUVE :
 *
 *   F0. E2E SSE MULTI-CHUNK (socket loopback) : une route Flux=fluxSSE dont
 *       surRequete fait 3 FluxEcrit -> le client recoit 3 morceaux framees
 *       `data: <payload>\n\n` en Transfer-Encoding: chunked, statut 200,
 *       Content-Type text/event-stream. Le corps streame VRAIMENT (au lieu
 *       d'un corps bufferise unique).
 *   F1. E2E OCTETS (socket loopback) : une route Flux=fluxOctets -> les
 *       morceaux partent BRUTS (aucun prefixe `data: `), concatenes sur le fil.
 *   F2. STATUT FIGE / MoiMeme-present (socket loopback) : surRequete pose
 *       MoiMeme..Reponse..CodeEtat = httpCree (201) AVANT le 1er FluxEcrit ->
 *       la ligne de statut du flux est « HTTP/1.1 201 » (fige a l'ouverture
 *       paresseuse,  §5). Couvre le chemin MoiMeme-present non exerce
 *       en P2.
 *   F3. MODE BUFFERISE INTACT (socket loopback) : une route SANS Flux garde
 *       exactement son comportement — succes bufferise 200, et un crash de
 *       handler -> 500 propre (surErreur/500 du chemin bufferise INCHANGE).
 *       Controle de non-regression du 3e mode.
 *   F4. ANTI-CROISEMENT (pool M-drains, drain direct) : deux routes flux
 *       concurrentes /flux-a (octets 'A') et /flux-b (octets 'B'), chacune
 *       poussant au-dela de la borne memoire donc PARQUEE a son point de yield
 *      . Drainees ensuite : le flux de A ne contient QUE des 'A',
 *       celui de B QUE des 'B'. Verrouille que FluxEcrit vise le flux AMBIANT
 *       (slot park/restore, P2) et JAMAIS x->jeton_courant (qu'un 2e drain a pu
 *       ecraser pendant le park).
 *   F5. ANTI-FAMINE NIVEAU SERVICE (analogue vm_concurrence_famine_test.c F1,
 *       mais via de VRAIES routes flux/service) : une route flux lente /lent
 *       parquee sur la contre-pression (jamais drainee) ne doit pas affamer une
 *       route saine bufferisee /sain deposee juste apres. Controle differentiel
 *       OWL_VM_THREADS=1 : un seul drain reste affame AVANT ET APRES l'impl.
 *
 * Montage : familles E2E via le patron joue_e2e (socket loopback + OwlMockPeer,
 * calque de http_dsl_service_test.c) ; familles concurrence via depose/attend/
 * drain direct (calque de vm_concurrence_famine_test.c), sans socket, pour un
 * controle deterministe du park.
 *
 * Execute via `owl --self-test-http-service-flux`.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../http_exec.h"
#include "../http_server.h"
#include "../http_service_runtime.h"
#include "../net_mock_peer.h"
#include "../vm.h"
#include "../gc.h"

extern void compiler_reset_poo_state(void);

#ifdef _WIN32
  #include <windows.h>
  #define SF_SLEEP(ms)      Sleep((DWORD)(ms))
  #define SF_SETENV_1(nom)  _putenv_s((nom), "1")
  #define SF_UNSETENV(nom)  _putenv_s((nom), "")
#else
  #include <time.h>
  static void sf_sleep_ms(int ms) {
      struct timespec ts;
      ts.tv_sec  = ms / 1000;
      ts.tv_nsec = (long)(ms % 1000) * 1000L * 1000L;
      nanosleep(&ts, NULL);
  }
  #define SF_SLEEP(ms)      sf_sleep_ms((int)(ms))
  #define SF_SETENV_1(nom)  setenv((nom), "1", 1)
  #define SF_UNSETENV(nom)  unsetenv((nom))
#endif

/* ================================================================
 * Comptage
 * ================================================================ */

#define NB_FAMILLES 8
static int g_pass[NB_FAMILLES] = {0, 0, 0, 0, 0, 0, 0, 0};
static int g_fail[NB_FAMILLES] = {0, 0, 0, 0, 0, 0, 0, 0};
static int g_famille = 0;

static void compte(int ok, const char* label, int ligne) {
    int f = (g_famille >= 0 && g_famille < NB_FAMILLES) ? g_famille : 0;
    if (ok) g_pass[f]++;
    else { g_fail[f]++; fprintf(stderr, "  FAIL SVF%d [%s] (ligne %d)\n", f, label, ligne); }
}

#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* ================================================================
 * Sources OWL
 * ================================================================ */

static const char* SRC_SSE =
    "ServiceFluxSSE est un ServiceREST\n"
    "    Diffuse est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode = httpGet\n"
    "            Chemin  = [\"sse\"]\n"
    "            Flux    = fluxSSE\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            FluxEcrit(\"alpha\")\n"
    "            FluxEcrit(\"beta\")\n"
    "            FluxEcrit(\"gamma\")\n"
    "        FIN\n"
    "    FIN\n"
    "FIN\n";

static const char* SRC_OCTETS =
    "ServiceFluxOctets est un ServiceREST\n"
    "    Diffuse est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode = httpGet\n"
    "            Chemin  = [\"raw\"]\n"
    "            Flux    = fluxOctets\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            FluxEcrit(\"AB\")\n"
    "            FluxEcrit(\"CD\")\n"
    "        FIN\n"
    "    FIN\n"
    "FIN\n";

/* Statut fige : le CodeEtat pose AVANT le 1er FluxEcrit gouverne la ligne de
 * statut du flux (201 httpCree). */
static const char* SRC_STATUT =
    "ServiceFluxStatut est un ServiceREST\n"
    "    Diffuse est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode = httpGet\n"
    "            Chemin  = [\"sse\"]\n"
    "            Flux    = fluxSSE\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            MoiMeme..Reponse..CodeEtat = httpCree\n"
    "            FluxEcrit(\"un\")\n"
    "            FluxEcrit(\"deux\")\n"
    "        FIN\n"
    "    FIN\n"
    "FIN\n";

/* Mode bufferise intact : une route sans Flux (succes) et une route sans Flux
 * qui crashe (-> 500 propre, chemin bufferise inchange). */
static const char* SRC_BUFFERISE =
    "ServiceBuf est un ServiceREST\n"
    "    Ok est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode  = httpGet\n"
    "            Chemin   = [\"ok\"]\n"
    "            Reponses = [httpOK]\n"
    "            CodeEtat = httpOK\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            MoiMeme..Reponse..Corps = \"bufok\"\n"
    "        FIN\n"
    "    FIN\n"
    "    Boum est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode  = httpGet\n"
    "            Chemin   = [\"boum\"]\n"
    "            Reponses = [httpOK]\n"
    "            CodeEtat = httpOK\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            nA est un entier = 1\n"
    "            nB est un entier = 0\n"
    "            nC est un entier = nA / nB\n"
    "            MoiMeme..Reponse..Corps = \"jamais\"\n"
    "        FIN\n"
    "    FIN\n"
    "FIN\n";

/* Anti-croisement : deux routes flux octets, chacune pousse ~1 Mo TROIS fois.
 * Le 2e push excede la borne memoire -> PARK ; apres reprise, le 3e FluxEcrit
 * RELIT le slot ambiant (owl_vm_flux_courant_get). C'est ce 3e push post-yield
 * qui exerce reellement le park/restore du slot : un restore casse ferait viser
 * a A le flux de B (2 pushes suffiraient a ne tester que le pointeur C local du
 * push parque, pas la relecture du slot). Repete construit le motif ~1 Mo. */
static const char* SRC_CROISEMENT =
    "ServiceCroise est un ServiceREST\n"
    "    FluxA est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode = httpGet\n"
    "            Chemin  = [\"flux-a\"]\n"
    "            Flux    = fluxOctets\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            sA est une chaine = Repete(\"AAAAAAAAAA\", 104858)\n"
    "            FluxEcrit(sA)\n"
    "            FluxEcrit(sA)\n"
    "            FluxEcrit(sA)\n"
    "        FIN\n"
    "    FIN\n"
    "    FluxB est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode = httpGet\n"
    "            Chemin  = [\"flux-b\"]\n"
    "            Flux    = fluxOctets\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            sB est une chaine = Repete(\"BBBBBBBBBB\", 104858)\n"
    "            FluxEcrit(sB)\n"
    "            FluxEcrit(sB)\n"
    "            FluxEcrit(sB)\n"
    "        FIN\n"
    "    FIN\n"
    "FIN\n";

/* Anti-famine : /lent (flux octets) parque sur la contre-pression (jamais
 * draine), /sain (bufferise) doit se resoudre pendant que /lent est parque. */
static const char* SRC_FAMINE =
    "ServiceFamine est un ServiceREST\n"
    "    Lent est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode = httpGet\n"
    "            Chemin  = [\"lent\"]\n"
    "            Flux    = fluxOctets\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            sL est une chaine = Repete(\"LLLLLLLLLL\", 104858)\n"
    "            FluxEcrit(sL)\n"
    "            FluxEcrit(sL)\n"
    "        FIN\n"
    "    FIN\n"
    "    Sain est une OperationHTTP\n"
    "        PROPRIETES\n"
    "            Methode  = httpGet\n"
    "            Chemin   = [\"sain\"]\n"
    "            Reponses = [httpOK]\n"
    "            CodeEtat = httpOK\n"
    "        FIN\n"
    "        PROCEDURE surRequete()\n"
    "            MoiMeme..Reponse..Corps = \"sain-ok\"\n"
    "        FIN\n"
    "    FIN\n"
    "FIN\n";

/* ================================================================
 * Patron E2E socket (calque de http_dsl_service_test.c::joue_e2e)
 * ================================================================ */

typedef struct {
    int    statut;
    char   reponse[OWL_MOCK_PEER_MAX_RECU + 1];
    size_t reponse_len;
} EchangeE2E;

static EchangeE2E joue_e2e(const char* octets, OwlHttpExecuteur* x) {
    EchangeE2E e;
    memset(&e, 0, sizeof(e));

    OwlTcpListener l;
    if (!owl_tcp_listener_ouvre(&l, "127.0.0.1", 0, 8, false)) return e;

    OwlHttpServeurConfig cfg;
    owl_http_serveur_config_defaut(&cfg);
    cfg.handler_rep      = owl_http_exec_handler_rep;
    cfg.handler_rep_user = x;

    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                       = OWL_MOCK_ROLE_CONNECTE;
    mc.hote                       = "127.0.0.1";
    mc.port                       = owl_tcp_listener_port(&l);
    mc.octets                     = octets;
    mc.octets_len                 = strlen(octets);
    mc.decoupe                    = OWL_MOCK_DECOUPE_BLOC;
    mc.lire_apres_ecriture        = 1;
    mc.timeout_lecture_ms         = 5000;
    mc.fermer_apres_ecriture      = 1;
    mc.fermer_envoi_avant_lecture = 1;

    OwlMockPeer* pair = owl_mock_peer_demarre(&mc);
    if (!pair) { owl_tcp_listener_ferme(&l); return e; }

    e.statut = owl_http_serveur_sert_une_connexion(&l, &cfg, 5000);

    owl_mock_peer_joint(pair);
    size_t rl = 0;
    const char* recu = owl_mock_peer_recu(pair, &rl);
    if (rl > OWL_MOCK_PEER_MAX_RECU) rl = OWL_MOCK_PEER_MAX_RECU;
    memcpy(e.reponse, recu, rl);
    e.reponse[rl] = '\0';
    e.reponse_len = rl;

    owl_mock_peer_libere(pair);
    owl_tcp_listener_ferme(&l);
    return e;
}

/* Compte les occurrences non chevauchantes de `motif` dans `s`. */
static int compte_occ(const char* s, const char* motif) {
    int n = 0;
    size_t ml = strlen(motif);
    const char* p = s;
    while ((p = strstr(p, motif)) != NULL) { n++; p += ml; }
    return n;
}

static OwlHttpExecuteur* cree_service(const char* src) {
    OwlHttpExecConfig cfg;
    owl_http_exec_config_defaut(&cfg);
    cfg.file_profondeur    = 16;
    cfg.plafond_attente_ms = 5000;
    cfg.source_owl         = src;
    cfg.service_mode       = 1;
    return owl_http_executeur_cree(&cfg);
}

/* ================================================================
 * F0 — E2E SSE multi-chunk
 * ================================================================ */

static void famille_0_sse_multichunk(void) {
    g_famille = 0;
    compiler_reset_poo_state();

    OwlHttpExecuteur* x = cree_service(SRC_SSE);
    if (!x) { CHECK(0, "sse_cree"); return; }
    CHECK(owl_http_executeur_demarre(x), "sse_demarre");

    EchangeE2E e = joue_e2e("GET /sse HTTP/1.1\r\nHost: a\r\n\r\n", x);

    CHECK(strstr(e.reponse, "HTTP/1.1 200 OK\r\n") == e.reponse, "sse_statut_200");
    CHECK(strstr(e.reponse, "Transfer-Encoding: chunked") != NULL, "sse_chunked");
    CHECK(strstr(e.reponse, "text/event-stream") != NULL, "sse_content_type");
    /* Les 3 morceaux SSE, chacun frame `data: <payload>\n\n`. */
    CHECK(strstr(e.reponse, "data: alpha\n\n") != NULL, "sse_chunk_alpha");
    CHECK(strstr(e.reponse, "data: beta\n\n")  != NULL, "sse_chunk_beta");
    CHECK(strstr(e.reponse, "data: gamma\n\n") != NULL, "sse_chunk_gamma");
    CHECK(compte_occ(e.reponse, "data: ") == 3, "sse_exactement_3_chunks");

    owl_http_executeur_arrete(x);
    owl_http_executeur_libere(x);
}

/* ================================================================
 * F1 — E2E octets bruts
 * ================================================================ */

static void famille_1_octets(void) {
    g_famille = 1;
    compiler_reset_poo_state();

    OwlHttpExecuteur* x = cree_service(SRC_OCTETS);
    if (!x) { CHECK(0, "oct_cree"); return; }
    CHECK(owl_http_executeur_demarre(x), "oct_demarre");

    EchangeE2E e = joue_e2e("GET /raw HTTP/1.1\r\nHost: a\r\n\r\n", x);

    CHECK(strstr(e.reponse, "HTTP/1.1 200 OK\r\n") == e.reponse, "oct_statut_200");
    CHECK(strstr(e.reponse, "Transfer-Encoding: chunked") != NULL, "oct_chunked");
    /* Octets bruts : aucun prefixe SSE, et les payloads apparaissent tels quels. */
    CHECK(strstr(e.reponse, "data: ") == NULL, "oct_pas_de_prefixe_sse");
    CHECK(strstr(e.reponse, "AB") != NULL, "oct_payload_ab");
    CHECK(strstr(e.reponse, "CD") != NULL, "oct_payload_cd");

    owl_http_executeur_arrete(x);
    owl_http_executeur_libere(x);
}

/* ================================================================
 * F2 — statut fige (MoiMeme-present) : 201 avant le 1er chunk
 * ================================================================ */

static void famille_2_statut_fige(void) {
    g_famille = 2;
    compiler_reset_poo_state();

    OwlHttpExecuteur* x = cree_service(SRC_STATUT);
    if (!x) { CHECK(0, "st_cree"); return; }
    CHECK(owl_http_executeur_demarre(x), "st_demarre");

    EchangeE2E e = joue_e2e("GET /sse HTTP/1.1\r\nHost: a\r\n\r\n", x);

    /* Le CodeEtat pose AVANT le 1er FluxEcrit gouverne la ligne de statut. */
    CHECK(strstr(e.reponse, "HTTP/1.1 201 ") == e.reponse, "st_statut_201_fige");
    CHECK(strstr(e.reponse, "data: un\n\n")   != NULL, "st_chunk_un");
    CHECK(strstr(e.reponse, "data: deux\n\n") != NULL, "st_chunk_deux");

    owl_http_executeur_arrete(x);
    owl_http_executeur_libere(x);
}

/* ================================================================
 * F3 — mode bufferise intact (succes 200 + crash 500)
 * ================================================================ */

static void famille_3_bufferise_intact(void) {
    g_famille = 3;
    compiler_reset_poo_state();

    OwlHttpExecuteur* x = cree_service(SRC_BUFFERISE);
    if (!x) { CHECK(0, "buf_cree"); return; }
    CHECK(owl_http_executeur_demarre(x), "buf_demarre");

    /* Route sans Flux : reponse bufferisee normale, PAS de chunked. */
    EchangeE2E ok = joue_e2e("GET /ok HTTP/1.1\r\nHost: a\r\n\r\n", x);
    CHECK(strstr(ok.reponse, "HTTP/1.1 200 OK\r\n") == ok.reponse, "buf_ok_200");
    CHECK(strstr(ok.reponse, "Transfer-Encoding: chunked") == NULL, "buf_ok_pas_chunked");
    CHECK(strstr(ok.reponse, "bufok") != NULL, "buf_ok_corps");

    /* Crash de handler sans Flux : 500 propre, sans fuite du corps. */
    EchangeE2E boum = joue_e2e("GET /boum HTTP/1.1\r\nHost: a\r\n\r\n", x);
    CHECK(strstr(boum.reponse, "HTTP/1.1 500") == boum.reponse, "buf_crash_500");
    CHECK(strstr(boum.reponse, "jamais") == NULL, "buf_crash_pas_de_fuite_corps");

    owl_http_executeur_arrete(x);
    owl_http_executeur_libere(x);
}

/* ================================================================
 * F4 — anti-croisement : deux flux parques, aucun croisement
 * ================================================================ */

/* Draine un flux jusqu'a son terminal, accumule les octets et compte les
 * occurrences des deux motifs 'A'/'B'. Borne d'iterations = garde anti-hang. */
typedef struct { long nbA; long nbB; size_t total; int terminal; } BilanDrain;

static BilanDrain draine_et_compte(OwlHttpRep* flux) {
    BilanDrain b; memset(&b, 0, sizeof(b));
    for (int garde = 0; garde < 2000000; garde++) {
        char* d = NULL; size_t l = 0;
        OwlHttpFluxTire t = owl_http_rep_flux_tire(flux, &d, &l);
        if (t == OWL_HTTP_FLUX_TIRE_DONNEE) {
            for (size_t i = 0; i < l; i++) {
                if (d[i] == 'A') b.nbA++;
                else if (d[i] == 'B') b.nbB++;
            }
            b.total += l;
            free(d);
            continue;
        }
        if (t == OWL_HTTP_FLUX_TIRE_VIDE) { SF_SLEEP(1); continue; }
        /* FINI / AVORTE / MORT : plus de donnees. */
        b.terminal = (int)t;
        break;
    }
    return b;
}

static void famille_4_anti_croisement(void) {
    g_famille = 4;
    compiler_reset_poo_state();

    OwlHttpExecuteur* x = cree_service(SRC_CROISEMENT);
    if (!x) { CHECK(0, "cx_cree"); return; }
    if (!owl_http_executeur_demarre(x)) {
        CHECK(0, "cx_demarre");
        owl_http_executeur_libere(x);
        return;
    }

    OwlHttpRequete rA, rB;
    memset(&rA, 0, sizeof(rA)); snprintf(rA.methode, sizeof(rA.methode), "GET"); rA.chemin = "/flux-a";
    memset(&rB, 0, sizeof(rB)); snprintf(rB.methode, sizeof(rB.methode), "GET"); rB.chemin = "/flux-b";
    OwlHttpJeton *jA = NULL, *jB = NULL;
    owl_http_executeur_depose(x, &rA, &jA);
    owl_http_executeur_depose(x, &rB, &jB);

    /* Les deux handlers demarrent sur le pool, ouvrent leur flux, et PARQUENT
     * sur leur 2e push (rien ne draine encore). attend rend chaque flux des
     * flux_demarre (1er chunk pret). */
    OwlHttpRep *fA = NULL, *fB = NULL;
    OwlHttpExecStatut sA = owl_http_executeur_attend(x, jA, &fA);
    OwlHttpExecStatut sB = owl_http_executeur_attend(x, jB, &fB);
    int fluxA = (sA == OWL_HTTP_EXEC_OK && fA != NULL && owl_http_rep_est_flux(fA));
    int fluxB = (sB == OWL_HTTP_EXEC_OK && fB != NULL && owl_http_rep_est_flux(fB));
    CHECK(fluxA, "cx_flux_a_demarre");
    CHECK(fluxB, "cx_flux_b_demarre");

    BilanDrain bA, bB; memset(&bA, 0, sizeof(bA)); memset(&bB, 0, sizeof(bB));
    if (fluxA) { bA = draine_et_compte(fA); owl_http_rep_flux_marque_consommateur_fini(fA); owl_http_rep_flux_relache(fA); }
    else if (fA) owl_http_rep_libere(fA);
    if (fluxB) { bB = draine_et_compte(fB); owl_http_rep_flux_marque_consommateur_fini(fB); owl_http_rep_flux_relache(fB); }
    else if (fB) owl_http_rep_libere(fB);

    /* AUCUN croisement : le flux de A ne contient QUE des 'A', celui de B QUE
     * des 'B'. Un slot ambiant mal park/restore ferait fuir un push de A dans
     * le flux de B (ou l'inverse) -> nbB(A) != 0 ou nbA(B) != 0. */
    CHECK(bA.nbA > 0 && bA.nbB == 0, "cx_flux_a_que_des_A");
    CHECK(bB.nbB > 0 && bB.nbA == 0, "cx_flux_b_que_des_B");
    /* Chaque flux a livre ses TROIS pushes (~3 Mo) : le 3e est emis APRES la
     * reprise du park, donc apres relecture du slot ambiant -> preuve que le
     * restore a bien ramene CE ctx (et pas celui de l'autre flux concurrent). */
    CHECK(bA.total >= 3000000, "cx_flux_a_trois_pushes");
    CHECK(bB.total >= 3000000, "cx_flux_b_trois_pushes");

    owl_http_executeur_arrete(x);
    owl_http_executeur_libere(x);
}

/* ================================================================
 * F5 — anti-famine niveau service
 * ================================================================ */

typedef struct {
    OwlHttpExecStatut statutSain;
    uint64_t          tSain;
    int               demarre;
} ScenarioFamine;

static ScenarioFamine famine_joue(int forcer_un_thread) {
    ScenarioFamine res; memset(&res, 0, sizeof(res));
    if (forcer_un_thread) SF_SETENV_1("OWL_VM_THREADS");

    compiler_reset_poo_state();
    OwlHttpExecConfig cfg;
    owl_http_exec_config_defaut(&cfg);
    cfg.file_profondeur    = 16;
    cfg.plafond_attente_ms = 400;   /* borne l'attente d'un job jamais demarre */
    cfg.source_owl         = SRC_FAMINE;
    cfg.service_mode       = 1;

    OwlHttpExecuteur* x = owl_http_executeur_cree(&cfg);
    res.demarre = (x != NULL) && owl_http_executeur_demarre(x);
    if (!res.demarre) {
        if (x) owl_http_executeur_libere(x);
        res.statutSain = OWL_HTTP_EXEC_SATURE;
        if (forcer_un_thread) SF_UNSETENV("OWL_VM_THREADS");
        return res;
    }

    OwlHttpRequete rL, rS;
    memset(&rL, 0, sizeof(rL)); snprintf(rL.methode, sizeof(rL.methode), "GET"); rL.chemin = "/lent";
    memset(&rS, 0, sizeof(rS)); snprintf(rS.methode, sizeof(rS.methode), "GET"); rS.chemin = "/sain";
    OwlHttpJeton *jL = NULL, *jS = NULL;
    owl_http_executeur_depose(x, &rL, &jL);
    owl_http_executeur_depose(x, &rS, &jS);

    /* Laisse le pool entamer /lent et le parquer sur sa contre-pression avant
     * de mesurer /sain (sinon on mesurerait un retard de demarrage). */
    SF_SLEEP(150);

    OwlHttpRep* repS = NULL;
    uint64_t t0 = owl_tcp_server_horloge_ms();
    res.statutSain = owl_http_executeur_attend(x, jS, &repS);
    res.tSain      = owl_tcp_server_horloge_ms() - t0;
    if (repS) owl_http_rep_libere(repS);

    /* Teardown SANS HANG : debloque /lent (flux via essaie -> consommateur_fini)
     * AVANT arrete (dont l'attente de fin de thread est sans borne). */
    OwlHttpRep* repL = NULL;
    for (int i = 0; i < 400; i++) {
        OwlHttpEssaie es = owl_http_executeur_essaie(x, jL, &repL);
        if (es == OWL_HTTP_ESSAIE_FLUX && repL) break;
        if (es == OWL_HTTP_ESSAIE_BUFFERISE) { if (repL) { owl_http_rep_libere(repL); repL = NULL; } break; }
        if (es == OWL_HTTP_ESSAIE_SATURE) break;
        SF_SLEEP(5);
    }
    if (repL && owl_http_rep_est_flux(repL)) {
        owl_http_rep_flux_marque_consommateur_fini(repL);
        owl_http_rep_flux_relache(repL);
    } else if (repL) {
        owl_http_rep_libere(repL);
    }
    owl_http_executeur_arrete(x);
    owl_http_executeur_libere(x);

    if (forcer_un_thread) SF_UNSETENV("OWL_VM_THREADS");
    return res;
}

static void famille_5_anti_famine(void) {
    g_famille = 5;

    ScenarioFamine cible    = famine_joue(0);
    ScenarioFamine controle = famine_joue(1);

    fprintf(stderr,
            "  [f5] cible(defaut) statutSain=%s tSain=%lums | "
            "controle(OWL_VM_THREADS=1) statutSain=%s tSain=%lums\n",
            cible.statutSain    == OWL_HTTP_EXEC_OK ? "OK" : "SATURE", (unsigned long)cible.tSain,
            controle.statutSain == OWL_HTTP_EXEC_OK ? "OK" : "SATURE", (unsigned long)controle.tSain);

    CHECK(cible.demarre,    "famine_cible_demarre");
    CHECK(controle.demarre, "famine_controle_demarre");

    /* CIBLE : /sain se resout pendant que /lent est parque (yield cooperatif). */
    CHECK(cible.statutSain == OWL_HTTP_EXEC_OK, "famine_sain_se_resout_pendant_lent_parque");
    CHECK(cible.tSain < 350, "famine_sain_resout_vite_sans_attendre_le_plafond");

    /* CONTROLE differentiel : un seul drain reste affame (le thread unique est
     * bloque dans /lent, aucun autre pour servir /sain). Doit rester vrai
     * AVANT ET APRES l'impl -> rend l'assertion cible non triviale. */
    CHECK(controle.statutSain != OWL_HTTP_EXEC_OK, "famine_controle_un_seul_thread_reste_affame");
}

/* ================================================================
 * F6 — statique VM-free sous N flux
 *
 * N = OWL_VM_THREADS flux octets PARQUES sur la contre-pression occupent TOUS
 * les threads de drain VM (meme montage que F5, mais N flux au lieu d'un). Un
 * GET sur une ressource statique (montage FichiersStatiques, 100% C — ni VM ni
 * GC) doit etre servi RAPIDEMENT via owl_http_exec_handler_rep, le point
 * d'entree transport partage par owl serve ET owl dev. Apres , le
 * service sans-VM contourne la FIFO executeur et le pool de drain -> jamais
 * affame. AVANT le fix, le statique faisait la queue dans la MEME FIFO
 * (execute_service_job) derriere les flux parques -> famine (503/plafond).
 *
 * Differentiel (reste rouge AVANT ET APRES) : une route VM bufferisee (/sain)
 * deposee sous les memes N flux reste affamee — le bypass ne vise QUE le
 * sans-VM. Rend l'assertion statique non triviale (pas un elargissement du
 * pool). Meme discipline de park que famine_joue (F5).
 * ================================================================ */

#ifdef _WIN32
  #include <direct.h>
  #define SF_MKDIR(p) _mkdir(p)
  #define SF_RMDIR(p) _rmdir(p)
#else
  #include <sys/stat.h>
  #include <unistd.h>
  #define SF_MKDIR(p) mkdir((p), 0755)
  #define SF_RMDIR(p) rmdir(p)
#endif

static void sf_setenv_val(const char* n, const char* v) {
#ifdef _WIN32
    _putenv_s(n, v);
#else
    if (v[0]) setenv(n, v, 1); else unsetenv(n);
#endif
}

static void famille_6_statique_sous_flux(void) {
    g_famille = 6;
    compiler_reset_poo_state();

    const int N = 4;                       /* = OWL_VM_THREADS fixe ci-dessous */
    sf_setenv_val("OWL_VM_THREADS", "4");  /* plafond deterministe */

    /* Ressource statique sur disque (dossier + fichier crees pour le test,
     * resolus relativement au CWD du runner). */
    const char* dir  = "famine_assets_f6";
    const char* body = "console.log('rain');\n";
    SF_MKDIR(dir);
    char assetPath[256];
    snprintf(assetPath, sizeof(assetPath), "%s/app.js", dir);
    FILE* af = fopen(assetPath, "wb");
    if (af) { fwrite(body, 1, strlen(body), af); fclose(af); }

    OwlHttpExecConfig cfg;
    owl_http_exec_config_defaut(&cfg);
    cfg.file_profondeur    = 16;
    cfg.plafond_attente_ms = 400;          /* borne l'attente d'un job jamais draine */
    cfg.source_owl         = SRC_FAMINE;   /* /lent (flux) + /sain (bufferise) */
    cfg.service_mode       = 1;

    OwlHttpExecuteur* x = owl_http_executeur_cree(&cfg);
    int demarre = (x != NULL) && owl_http_executeur_demarre(x);
    CHECK(demarre, "f6_demarre");
    if (!demarre) {
        if (x) owl_http_executeur_libere(x);
        sf_setenv_val("OWL_VM_THREADS", "");
        return;
    }

    /* Montage pose APRES la compilation (qui reset les montages avec les
     * routes). Prefixe canonique /static -> dossier cree ci-dessus. */
    owl_service_static_mount_add("/static", dir);

    /* N flux octets lents : chacun pousse au-dela de la borne memoire et PARQUE
     * sur sa contre-pression (jamais draine) -> occupe un thread de drain. */
    OwlHttpRequete rL; memset(&rL, 0, sizeof(rL));
    snprintf(rL.methode, sizeof(rL.methode), "GET"); rL.chemin = "/lent";
    OwlHttpJeton* jL[8] = {0};
    for (int i = 0; i < N; i++) owl_http_executeur_depose(x, &rL, &jL[i]);

    /* Laisse le pool entamer les N flux et les parquer avant de mesurer. */
    SF_SLEEP(200);

    /* Mesure : GET /static/app.js via le point d'entree transport reel. Doit
     * etre 200 bufferise et RAPIDE malgre les N flux parques. */
    OwlHttpRequete rStat; memset(&rStat, 0, sizeof(rStat));
    snprintf(rStat.methode, sizeof(rStat.methode), "GET"); rStat.chemin = "/static/app.js";
    uint64_t t0 = owl_tcp_server_horloge_ms();
    OwlHttpRep* repStat = owl_http_exec_handler_rep(&rStat, x);
    uint64_t tStat = owl_tcp_server_horloge_ms() - t0;

    int    statStatique = repStat ? owl_http_rep_statut(repStat)      : 0;
    int    pasFlux      = repStat ? !owl_http_rep_est_flux(repStat)   : 0;
    size_t lenStat      = repStat ? owl_http_rep_longueur(repStat)    : 0;
    if (repStat) owl_http_rep_libere(repStat);

    /* Differentiel : une route VM bufferisee reste affamee sous les memes flux
     * (le bypass ne couvre QUE le sans-VM). AVANT ET APRES le fix. */
    OwlHttpRequete rSain; memset(&rSain, 0, sizeof(rSain));
    snprintf(rSain.methode, sizeof(rSain.methode), "GET"); rSain.chemin = "/sain";
    OwlHttpRep* repSain = owl_http_exec_handler_rep(&rSain, x);
    int statSain = repSain ? owl_http_rep_statut(repSain) : 0;
    if (repSain) owl_http_rep_libere(repSain);

    fprintf(stderr,
            "  [f6] statique: statut=%d tStat=%lums len=%zu | VM bufferise /sain: statut=%d\n",
            statStatique, (unsigned long)tStat, lenStat, statSain);

    /* CIBLE : statique 200, bufferise, et VITE malgre N flux parques. */
    CHECK(statStatique == 200,        "f6_statique_200_sous_n_flux");
    CHECK(pasFlux,                    "f6_statique_bufferise");
    CHECK(lenStat == strlen(body),    "f6_statique_corps_complet");
    CHECK(tStat < 200,                "f6_statique_rapide_hors_fifo");

    /* DIFFERENTIEL : la route VM reste affamee -> l'assertion statique n'est pas
     * un simple agrandissement du pool. */
    CHECK(statSain != 200,            "f6_route_vm_reste_affamee");

    /* Teardown SANS HANG : debloque chaque flux parque avant arrete (dont
     * l'attente de fin de thread est sans borne). */
    for (int i = 0; i < N; i++) {
        if (!jL[i]) continue;
        OwlHttpRep* repL = NULL;
        for (int k = 0; k < 400; k++) {
            OwlHttpEssaie es = owl_http_executeur_essaie(x, jL[i], &repL);
            if (es == OWL_HTTP_ESSAIE_FLUX && repL) break;
            if (es == OWL_HTTP_ESSAIE_BUFFERISE) { if (repL) { owl_http_rep_libere(repL); repL = NULL; } break; }
            if (es == OWL_HTTP_ESSAIE_SATURE) break;
            SF_SLEEP(5);
        }
        if (repL && owl_http_rep_est_flux(repL)) {
            owl_http_rep_flux_marque_consommateur_fini(repL);
            owl_http_rep_flux_relache(repL);
        } else if (repL) {
            owl_http_rep_libere(repL);
        }
    }
    owl_http_executeur_arrete(x);
    owl_http_executeur_libere(x);

    owl_service_static_mount_reset();
    remove(assetPath);
    SF_RMDIR(dir);
    sf_setenv_val("OWL_VM_THREADS", "");
}

/* ================================================================
 * F7 — swap d'executeur pendant un jeton async EN VOL
 *
 * Verrou C du handoff async « provider » d'owl dev : le transport EMPRUNTE un
 * executeur par requete flux (vtable async_emprunte/async_rend de
 * OwlHttpServeurConfig), le DEPOSE, et le reacteur resout le jeton via essaie.
 * L'emprunt (compte par le provider) maintient l'executeur en vie TANT QUE le
 * reacteur peut y toucher ; il est rendu des que le jeton se resout (hd->jeton
 * -> NULL). Un reload d'owl dev qui attend emprunt==0 avant arrete+libere ne
 * peut donc JAMAIS liberer un executeur sur lequel le reacteur fait encore
 * essaie/abandonne.
 *
 * Ce test modelise le provider (compteur d'emprunts, sans la logique de reload)
 * et prouve, a travers le VRAI transport (pool reacteur + socket loopback) :
 *   - le handoff passe par async_emprunte (emprunts_tot == 1 pour 1 requete) :
 *     c'est le DISCRIMINANT — ROUGE sans l'impl (le transport ignore
 *     async_emprunte et sert le flux en synchrone), VERT une fois sert_requete
 *     cable sur le vtable provider.
 *   - l'emprunt est rendu EXACTEMENT une fois (borrow revient a 0 a la
 *     resolution) : ni fuite (un reload bloquerait) ni double-rendu.
 *   - SWAP : une fois borrow==0, l'ancien executeur est arrete+libere et un
 *     second executeur sert la requete suivante — aucun essaie/abandonne sur
 *     l'executeur libere (garde ASan sur le scenario UAF reel).
 * ================================================================ */

#ifdef _WIN32
  typedef CRITICAL_SECTION sf_mx_t;
  static void sf_mx_init(sf_mx_t* m)    { InitializeCriticalSection(m); }
  static void sf_mx_detruit(sf_mx_t* m) { DeleteCriticalSection(m); }
  static void sf_mx_lock(sf_mx_t* m)    { EnterCriticalSection(m); }
  static void sf_mx_unlock(sf_mx_t* m)  { LeaveCriticalSection(m); }
#else
  #include <pthread.h>
  typedef pthread_mutex_t sf_mx_t;
  static void sf_mx_init(sf_mx_t* m)    { pthread_mutex_init(m, NULL); }
  static void sf_mx_detruit(sf_mx_t* m) { pthread_mutex_destroy(m); }
  static void sf_mx_lock(sf_mx_t* m)    { pthread_mutex_lock(m); }
  static void sf_mx_unlock(sf_mx_t* m)  { pthread_mutex_unlock(m); }
#endif

typedef struct {
    OwlHttpExecuteur* x;            /* executeur courant (swappe par le test) */
    long              borrow;       /* emprunts en vol */
    long              emprunts_tot; /* total emprunts (preuve de handoff) */
    sf_mx_t           mx;
} SwapProvider;

/* Miroir du vtable owl dev : classe flux sous verrou (seules les routes flux
 * migrent au reacteur), compte l'emprunt et rend l'executeur courant. */
static OwlHttpExecuteur* swap_emprunte(void* user, const OwlHttpRequete* req) {
    SwapProvider* p = (SwapProvider*)user;
    if (!owl_http_service_route_est_flux(req->methode, req->chemin)) return NULL;
    sf_mx_lock(&p->mx);
    OwlHttpExecuteur* x = p->x;
    if (x) { p->borrow++; p->emprunts_tot++; }
    sf_mx_unlock(&p->mx);
    return x;
}

static void swap_rend(void* user, OwlHttpExecuteur* x) {
    SwapProvider* p = (SwapProvider*)user;
    (void)x;
    sf_mx_lock(&p->mx);
    p->borrow--;
    sf_mx_unlock(&p->mx);
}

static long swap_borrow_lu(SwapProvider* p) {
    sf_mx_lock(&p->mx); long b = p->borrow; sf_mx_unlock(&p->mx); return b;
}
static long swap_tot_lu(SwapProvider* p) {
    sf_mx_lock(&p->mx); long t = p->emprunts_tot; sf_mx_unlock(&p->mx); return t;
}

/* Client MockPeer minimal : un GET, une lecture bornee (calque de
 * http_reacteur_stream_test.c::MP). */
typedef struct { OwlMockPeer* pair; char req[96]; } SfClient;

static void sf_client_get(SfClient* c, int port, const char* chemin, int timeout_ms) {
    memset(c, 0, sizeof(*c));
    snprintf(c->req, sizeof(c->req), "GET %s HTTP/1.1\r\nHost: h\r\n\r\n", chemin);
    OwlMockPeerConfig mc;
    owl_mock_peer_config_defaut(&mc);
    mc.role                       = OWL_MOCK_ROLE_CONNECTE;
    mc.hote                       = "127.0.0.1";
    mc.port                       = port;
    mc.octets                     = c->req;
    mc.octets_len                 = strlen(c->req);
    mc.decoupe                    = OWL_MOCK_DECOUPE_BLOC;
    mc.lire_apres_ecriture        = 1;
    mc.fermer_envoi_avant_lecture = 1;
    mc.timeout_lecture_ms         = timeout_ms;
    mc.fermer_apres_ecriture      = 1;
    c->pair = owl_mock_peer_demarre(&mc);
}
static void sf_client_joint(SfClient* c)  { if (c->pair) owl_mock_peer_joint(c->pair); }
static void sf_client_libere(SfClient* c) { if (c->pair) { owl_mock_peer_libere(c->pair); c->pair = NULL; } }
static const char* sf_client_recu(const SfClient* c) {
    if (!c->pair) return "";
    size_t l = 0;
    return owl_mock_peer_recu(c->pair, &l);
}

static void famille_7_swap_executeur(void) {
    g_famille = 7;
    compiler_reset_poo_state();

    SwapProvider prov;
    memset(&prov, 0, sizeof(prov));
    sf_mx_init(&prov.mx);

    OwlHttpExecuteur* x1 = cree_service(SRC_SSE);
    if (!x1 || !owl_http_executeur_demarre(x1)) {
        CHECK(0, "swap_x1_demarre");
        if (x1) owl_http_executeur_libere(x1);
        sf_mx_detruit(&prov.mx);
        return;
    }
    prov.x = x1;

    OwlTcpListener l;
    if (!owl_tcp_listener_ouvre(&l, "127.0.0.1", 0, 8, false)) {
        CHECK(0, "swap_ecoute");
        owl_http_executeur_arrete(x1); owl_http_executeur_libere(x1);
        sf_mx_detruit(&prov.mx);
        return;
    }

    OwlHttpServeurConfig cfg;
    owl_http_serveur_config_defaut(&cfg);
    cfg.handler_rep         = owl_http_exec_handler_rep;  /* controle inline */
    cfg.handler_rep_user    = x1;
    cfg.async_provider_user = &prov;                      /* vtable provider (owl dev) */
    cfg.async_emprunte      = swap_emprunte;
    cfg.async_rend          = swap_rend;

    OwlTcpPoolConfig pc;
    owl_tcp_pool_config_defaut(&pc);
    pc.nb_workers     = 4;
    pc.connexions_max = 4;

    OwlTcpPool* pool = owl_http_serveur_pool_demarre(&l, &cfg, &pc);
    if (!pool) {
        CHECK(0, "swap_pool");
        owl_tcp_listener_ferme(&l);
        owl_http_executeur_arrete(x1); owl_http_executeur_libere(x1);
        sf_mx_detruit(&prov.mx);
        return;
    }
    int port = owl_tcp_listener_port(&l);

    /* --- 1re requete flux : passe par le handoff async (emprunte -> depose ->
     * reacteur resout -> rend). --- */
    SfClient c1;
    sf_client_get(&c1, port, "/sse", 8000);
    sf_client_joint(&c1);
    const char* r1 = sf_client_recu(&c1);

    CHECK(strstr(r1, "data: alpha\n\n") != NULL, "swap_flux1_servi");
    CHECK(strstr(r1, "data: gamma\n\n") != NULL, "swap_flux1_complet");
    /* DISCRIMINANT : le handoff a emprunte l'executeur via le provider. ROUGE
     * sans l'impl (le transport ignore async_emprunte et sert en synchrone). */
    CHECK(swap_tot_lu(&prov) == 1, "swap_handoff_via_emprunte");
    /* Emprunt rendu EXACTEMENT une fois : borrow revient a 0 a la resolution. */
    CHECK(swap_borrow_lu(&prov) == 0, "swap_emprunt_rendu_une_fois");
    sf_client_libere(&c1);

    /* --- SWAP (discipline reload owl dev) : borrow==0 -> couper les nouveaux
     * emprunts (prov.x=NULL, analogue de en_reload), arreter+liberer x1 AVANT
     * de creer x2 (une seule VM a la fois), puis x2 prend la releve. La garde
     * (borrow==0 avant libere) est exactement la discipline du reload : aucun
     * essaie/abandonne ne peut toucher x1 libere (ASan sur le scenario UAF). --- */
    CHECK(swap_borrow_lu(&prov) == 0, "swap_garde_borrow_zero_avant_libere");

    sf_mx_lock(&prov.mx);
    prov.x = NULL;   /* plus d'emprunt sur x1 pendant la fenetre de swap */
    sf_mx_unlock(&prov.mx);

    owl_http_executeur_arrete(x1);
    owl_http_executeur_libere(x1);
    compiler_reset_poo_state();   /* registre compile-time global : reset avant le 2e executeur */

    OwlHttpExecuteur* x2 = cree_service(SRC_SSE);
    int x2_ok = (x2 != NULL) && owl_http_executeur_demarre(x2);
    CHECK(x2_ok, "swap_x2_demarre");

    sf_mx_lock(&prov.mx);
    prov.x = x2_ok ? x2 : NULL;
    sf_mx_unlock(&prov.mx);
    cfg.handler_rep_user = x2;   /* l'inline suit aussi le swap */

    if (x2_ok) {
        SfClient c2;
        sf_client_get(&c2, port, "/sse", 8000);
        sf_client_joint(&c2);
        const char* r2 = sf_client_recu(&c2);
        CHECK(strstr(r2, "data: alpha\n\n") != NULL, "swap_flux2_servi_apres_swap");
        CHECK(swap_tot_lu(&prov) == 2, "swap_handoff2_via_emprunte");
        CHECK(swap_borrow_lu(&prov) == 0, "swap_emprunt2_rendu");
        sf_client_libere(&c2);
    }

    owl_tcp_pool_arrete(pool);
    owl_tcp_listener_ferme(&l);
    if (x2_ok) { owl_http_executeur_arrete(x2); owl_http_executeur_libere(x2); }
    else if (x2) owl_http_executeur_libere(x2);
    sf_mx_detruit(&prov.mx);
}

/* ================================================================
 * Point d'entree
 * ================================================================ */

int http_service_flux_self_test_run(void);

int http_service_flux_self_test_run(void) {
    fprintf(stderr, "[http_service_flux] feat/1834 P3 — 3e mode d'execution flux\n");

    famille_0_sse_multichunk();
    famille_1_octets();
    famille_2_statut_fige();
    famille_3_bufferise_intact();
    famille_4_anti_croisement();
    famille_5_anti_famine();
    famille_6_statique_sous_flux();
    famille_7_swap_executeur();

    int total_pass = 0, total_fail = 0;
    for (int i = 0; i < NB_FAMILLES; i++) { total_pass += g_pass[i]; total_fail += g_fail[i]; }
    fprintf(stderr, "[http_service_flux] %d passes, %d echecs\n", total_pass, total_fail);
    return total_fail;
}
