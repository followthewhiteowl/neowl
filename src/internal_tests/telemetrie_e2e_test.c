// SPDX-License-Identifier: AGPL-3.0-only
/* telemetrie_e2e_test.c — chaine COMPLETE de telemetrie, bout en bout.
 *
 * Les deux moities de la telemetrie sont deja couvertes separement :
 *   - telemetrie_hook_test.c : code OWL -> hooks VM -> accesseurs (sans export).
 *   - telemetrie_export_test.c : moteur -> faux sink OTLP (evenements SYNTHETIQUES).
 *
 * Ce test JOINT les deux : un vrai programme OWL s'execute avec la telemetrie
 * ACTIVEE (exactement comme TelemetrieActive : hooks d'auto-capture poses sur la
 * VM + thread exporteur demarre vers un endpoint local), le hook aplatit les
 * noms/durees/timestamps REELS des procedures, le moteur agrege et POST en
 * OTLP/HTTP+JSON, et un faux collecteur local (telemetrie_mock_sink) recoit le
 * corps. On asserte alors que le payload contient les metriques AUTO-CAPTEES de
 * l'execution reelle : noms des procedures, compteurs d'appels coherents (la
 * recursive = exactement N), durees > 0, et attributs ressource.
 *
 * Determinisme : flush SYNCHRONE (owl_telemetrie_flush), flush periodique
 * neutralise (intervalle 60 s). Aucun sleep, aucune dependance au timing reseau.
 *
 * Regle d'or GC : on NE modifie PAS le contrat (hook aplatit sur le thread VM,
 * exporteur 100 % C qui ne touche jamais la VM) — on le TESTE de bout en bout.
 *
 * Branche sur `owl --self-test-telemetrie-e2e` (cf. src/main.c). Retourne 0 si
 * tout passe, sinon le nombre d'echecs. */

#include "../vm.h"
#include "../owl_telemetrie.h"
#include "telemetrie_mock_sink.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef _WIN32
  #include <winsock2.h>
#else
  #include <unistd.h>   /* gethostname (controle d'anonymat) */
#endif

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(expr, label) do { \
    if (expr) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "  FAIL [%s] at line %d: " #expr "\n", (label), __LINE__); \
    } \
} while (0)

/* ================================================================
 * Programme OWL de test : deux procedures aux comptes connus, dont une
 * recursive. Fact(12) -> 12 appels (x=12..1, chacun atteint son OP_RETURN) ;
 * Feuille() appelee 3 fois. Le top-level (ObjFunction sans nom) n'est PAS
 * instrumente. 12! = 479001600 tient dans un entier. La profondeur 12 garantit
 * un temps agrege mesurable (duree > 0) sans dependre d'un appel trivial isole.
 * ================================================================ */
static const char* FIXTURE_E2E =
    "PROCEDURE Fact(x est un entier) : entier\n"
    "  SI x <= 1 ALORS\n"
    "    RENVOYER 1\n"
    "  FIN\n"
    "  RENVOYER x * Fact(x - 1)\n"
    "FIN\n"
    "PROCEDURE Feuille() : entier\n"
    "  RENVOYER 7\n"
    "FIN\n"
    "n est un entier = Fact(12)\n"
    "Feuille()\n"
    "Feuille()\n"
    "Feuille()\n";

/* ================================================================
 * Helpers d'inspection du payload OTLP.
 *
 * La metrique de comptage « owl.traitement.appels » precede « owl.traitement.
 * duree » dans le corps ; chaque datapoint a la forme :
 *   {"attributes":[{"key":"traitement",...,"stringValue":"<nom>"}],
 *    "startTimeUnixNano":"..","timeUnixNano":"..","asInt":"<compteur>"}
 * On isole la section appels, on y trouve le nom, puis le premier "asInt"
 * suivant (celui du meme datapoint). Cela LIE le nom a son compteur — un simple
 * strstr global ne le prouverait pas.
 * ================================================================ */

/* Renvoie le compteur d'appels (asInt) associe a `nom` dans la metrique
 * owl.traitement.appels, ou -1 si introuvable. */
static long long compteur_appels(const char* corps, const char* nom) {
    const char* sec = strstr(corps, "owl.traitement.appels");
    if (!sec) return -1;
    const char* fin = strstr(sec, "owl.traitement.duree");  /* borne de section */
    const char* occ = strstr(sec, nom);
    if (!occ || (fin && occ >= fin)) return -1;
    const char* ai = strstr(occ, "\"asInt\":\"");
    if (!ai || (fin && ai >= fin)) return -1;
    ai += strlen("\"asInt\":\"");
    return strtoll(ai, NULL, 10);
}

/* Renvoie la somme des durees (champ "sum" de l'histogramme) associee a `nom`
 * dans owl.traitement.duree, ou -1.0 si introuvable. */
static double somme_durees(const char* corps, const char* nom) {
    const char* sec = strstr(corps, "owl.traitement.duree");
    if (!sec) return -1.0;
    const char* fin = strstr(sec, "owl.telemetrie.evenements_perdus");
    const char* occ = strstr(sec, nom);
    if (!occ || (fin && occ >= fin)) return -1.0;
    const char* s = strstr(occ, "\"sum\":");
    if (!s || (fin && s >= fin)) return -1.0;
    s += strlen("\"sum\":");
    return strtod(s, NULL);
}

/* ================================================================
 * Scenario unique : chaine complete.
 * ================================================================ */
static void scenario_chaine_complete(void) {
    TeleMockSink sink;
    if (!tele_mock_sink_demarre(&sink)) { CHECK(0, "sink_demarre"); return; }

    /* Active la telemetrie comme le ferait TelemetrieActive : config vers le
     * faux collecteur local, hooks d'auto-capture poses sur la VM (le hook proc
     * EST owl_telemetrie_push_event, la vraie colle de stdlib_telemetrie.c),
     * thread exporteur demarre. */
    OwlTelemetrieConfig cfg;
    owl_telemetrie_config_defaut(&cfg);
    cfg.actif = 1;
    snprintf(cfg.endpoint, sizeof(cfg.endpoint), "http://127.0.0.1:%d", sink.port);
    snprintf(cfg.service_nom, sizeof(cfg.service_nom), "owl-e2e");
    snprintf(cfg.service_version, sizeof(cfg.service_version), "9.9");
    snprintf(cfg.environnement, sizeof(cfg.environnement), "test-e2e");
    cfg.flush_intervalle_ms = 60000;   /* pas de flush periodique parasite */

    CHECK(owl_telemetrie_init(&cfg), "init");
    vm_set_telemetrie_hooks(owl_telemetrie_push_event, NULL);
    CHECK(owl_telemetrie_start(), "start");
    CHECK(owl_telemetrie_thread_actif() == 1, "thread_actif");

    /* Execution REELLE du programme : c'est la VM qui date et compte. */
    InterpretResult r = vm_interpret(FIXTURE_E2E);
    CHECK(r == INTERPRET_OK, "programme_ok");

    /* Drain synchrone : un lot est serialise et POST avant de rendre la main. */
    owl_telemetrie_flush();
    CHECK(owl_telemetrie_batches_envoyes() >= 1, "un_lot_emis");
    CHECK(owl_telemetrie_dropped_count() == 0, "aucun_evenement_perdu");

    /* Desarme (comme TelemetrieDesactive) puis teardown du moteur. */
    vm_set_telemetrie_hooks(NULL, NULL);
    owl_telemetrie_stop();
    CHECK(owl_telemetrie_thread_actif() == 0, "thread_joint");
    owl_telemetrie_shutdown();

    tele_mock_sink_joint(&sink);

    /* --- Assertions sur le payload RECU par le faux collecteur --- */
    const char* b = sink.corps;
    CHECK(sink.corps_len > 0, "sink_a_recu_un_corps");
    CHECK(strstr(sink.requete, "POST /v1/metrics HTTP/1.1") != NULL, "requete_post_metrics");

    /* Attributs ressource. */
    CHECK(strstr(b, "\"service.name\"") != NULL, "resource_service_name");
    CHECK(strstr(b, "owl-e2e") != NULL, "resource_service_valeur");
    CHECK(strstr(b, "\"service.version\"") != NULL, "resource_service_version");
    CHECK(strstr(b, "\"9.9\"") != NULL, "resource_version_valeur");
    CHECK(strstr(b, "\"os.type\"") != NULL, "resource_os_type");
    CHECK(strstr(b, "\"deployment.environment\"") != NULL, "resource_environnement");

    /* Metriques auto-captees : les deux familles + les noms REELS. */
    CHECK(strstr(b, "\"owl.traitement.appels\"") != NULL, "metrique_compteur");
    CHECK(strstr(b, "\"owl.traitement.duree\"") != NULL, "metrique_histogramme");
    CHECK(strstr(b, "Fact") != NULL, "procedure_fact_presente");
    CHECK(strstr(b, "Feuille") != NULL, "procedure_feuille_presente");

    /* Compteurs d'appels COHERENTS, lies a leur procedure : la recursive est
     * appelee exactement 12 fois, la feuille exactement 3 fois. */
    CHECK(compteur_appels(b, "Fact") == 12, "compteur_fact_12");
    CHECK(compteur_appels(b, "Feuille") == 3, "compteur_feuille_3");

    /* Durees REELLES > 0 : la somme des durees capturees pour la recursive
     * (12 frames imbriquees) doit etre strictement positive. */
    CHECK(somme_durees(b, "Fact") > 0.0, "duree_fact_positive");

    if (g_fail > 0)
        fprintf(stderr, "  [e2e] corps=[%.*s]\n", (int)sink.corps_len, b);
}

/* ================================================================
 * Scenario materiel : le drapeau Capture=materiel commande
 * l'emission d'attributs ressource materiel NON-IDENTIFIANTS dans le payload
 * OTLP. Trois proprietes testees, sur un payload REELLEMENT recu par le sink :
 *   - ON  -> host.arch / os.description / host.cpu.count / host.memory.total
 *            presents (le drapeau n'est plus un no-op).
 *   - OFF -> ces attributs ABSENTS (le drapeau redevient signifiant).
 *   - dans les DEUX cas -> ZERO attribut identifiant (hostname, MAC, n° de
 *            serie, host.name/host.id) : la telemetrie reste anonyme.
 * Pas de VM : on pousse un evenement synthetique (meme moteur, meme
 * serialiseur que l'auto-capture). ================================= */

/* Asserte qu'aucun marqueur identifiant ne figure dans le payload. Le hostname
 * reel de la machine est recupere puis cherche explicitement : c'est le controle
 * negatif qui prouve qu'on n'emet pas de nom de machine. */
static void verifie_anonyme(const char* b, const char* etiquette) {
    char hote[256] = "";
    gethostname(hote, (int)sizeof(hote) - 1);
    hote[sizeof(hote) - 1] = '\0';

    char label[64];
    snprintf(label, sizeof(label), "%s_pas_hostname", etiquette);
    /* Hostname absent du corps (seulement si non trivial : "" / "localhost"
     * ne prouveraient rien). */
    if (hote[0] && strcmp(hote, "localhost") != 0)
        CHECK(strstr(b, hote) == NULL, label);

    snprintf(label, sizeof(label), "%s_pas_host_name", etiquette);
    CHECK(strstr(b, "host.name") == NULL, label);
    snprintf(label, sizeof(label), "%s_pas_host_id", etiquette);
    CHECK(strstr(b, "\"host.id\"") == NULL, label);
    snprintf(label, sizeof(label), "%s_pas_mac", etiquette);
    CHECK(strstr(b, "mac.address") == NULL && strstr(b, "\"mac\"") == NULL, label);
    snprintf(label, sizeof(label), "%s_pas_serial", etiquette);
    CHECK(strstr(b, "serial") == NULL, label);
}

static void scenario_materiel(void) {
    /* --- ON : drapeau materiel pose --- */
    {
        TeleMockSink sink;
        if (!tele_mock_sink_demarre(&sink)) { CHECK(0, "mat_on_sink"); }
        else {
            OwlTelemetrieConfig cfg;
            owl_telemetrie_config_defaut(&cfg);
            cfg.actif = 1;
            cfg.capture = OWL_CAPTURE_MATERIEL;
            snprintf(cfg.endpoint, sizeof(cfg.endpoint), "http://127.0.0.1:%d", sink.port);
            snprintf(cfg.service_nom, sizeof(cfg.service_nom), "owl-mat");
            cfg.flush_intervalle_ms = 60000;

            CHECK(owl_telemetrie_init(&cfg), "mat_on_init");
            owl_telemetrie_push_event("T", 100, 1000000000ULL);
            owl_telemetrie_flush();
            CHECK(owl_telemetrie_batches_envoyes() >= 1, "mat_on_lot_emis");
            owl_telemetrie_shutdown();
            tele_mock_sink_joint(&sink);

            const char* b = sink.corps;
            CHECK(sink.corps_len > 0, "mat_on_corps_recu");
            CHECK(strstr(b, "\"host.arch\"") != NULL, "mat_on_host_arch");
            CHECK(strstr(b, "\"os.description\"") != NULL, "mat_on_os_description");
            CHECK(strstr(b, "\"host.cpu.count\"") != NULL, "mat_on_cpu_count");
            CHECK(strstr(b, "\"host.memory.total\"") != NULL, "mat_on_memory_total");
            verifie_anonyme(b, "mat_on");
            if (g_fail > 0)
                fprintf(stderr, "  [mat_on] corps=[%.*s]\n", (int)sink.corps_len, b);
        }
    }

    /* --- OFF : aucun drapeau -> aucun attribut materiel detaille --- */
    {
        TeleMockSink sink;
        if (!tele_mock_sink_demarre(&sink)) { CHECK(0, "mat_off_sink"); }
        else {
            OwlTelemetrieConfig cfg;
            owl_telemetrie_config_defaut(&cfg);
            cfg.actif = 1;
            cfg.capture = 0;
            snprintf(cfg.endpoint, sizeof(cfg.endpoint), "http://127.0.0.1:%d", sink.port);
            snprintf(cfg.service_nom, sizeof(cfg.service_nom), "owl-mat-off");
            cfg.flush_intervalle_ms = 60000;

            CHECK(owl_telemetrie_init(&cfg), "mat_off_init");
            owl_telemetrie_push_event("T", 100, 1000000000ULL);
            owl_telemetrie_flush();
            CHECK(owl_telemetrie_batches_envoyes() >= 1, "mat_off_lot_emis");
            owl_telemetrie_shutdown();
            tele_mock_sink_joint(&sink);

            const char* b = sink.corps;
            CHECK(sink.corps_len > 0, "mat_off_corps_recu");
            CHECK(strstr(b, "\"host.arch\"") == NULL, "mat_off_pas_host_arch");
            CHECK(strstr(b, "\"os.description\"") == NULL, "mat_off_pas_os_description");
            CHECK(strstr(b, "\"host.cpu.count\"") == NULL, "mat_off_pas_cpu_count");
            CHECK(strstr(b, "\"host.memory.total\"") == NULL, "mat_off_pas_memory_total");
            verifie_anonyme(b, "mat_off");
            if (g_fail > 0)
                fprintf(stderr, "  [mat_off] corps=[%.*s]\n", (int)sink.corps_len, b);
        }
    }
}

/* ================================================================
 * Entree.
 * ================================================================ */
int telemetrie_e2e_self_test_run(void) {
    g_pass = 0;
    g_fail = 0;

#ifdef _WIN32
    WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    scenario_chaine_complete();
    scenario_materiel();

    /* Filet : hooks bien desarmes en sortie. */
    vm_set_telemetrie_hooks(NULL, NULL);

    fprintf(stderr, "[telemetrie-e2e] %d passes, %d echecs\n", g_pass, g_fail);
    return g_fail;
}
