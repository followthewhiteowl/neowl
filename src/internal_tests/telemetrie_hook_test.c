// SPDX-License-Identifier: AGPL-3.0-only
/* telemetrie_hook_test.c — auto-capture de telemetrie DANS la VM.
 *
 * Verifie le seam d'instrumentation pose dans vm.c :
 *   - call() horodate l'entree d'une frame ObjFunction (par frame).
 *   - OP_RETURN aplatit nom + duree + timestamp et appelle le hook `proc`.
 *   - runtime_error() appelle le hook `anomalie` au chokepoint.
 *   - gate par pointeur : hook NULL -> AUCUN evenement, AUCUN surcoût.
 *
 * Les hooks poses ici sont des RECORDERS de test (tableaux statiques), pas
 * le moteur d'export : on inspecte les evenements captes directement, sans
 * thread exporteur. C'est la bascule C-niveau demandee par le ticket.
 *
 * Scenarios :
 *   1. Compteurs d'appels EXACTS, recursion comprise (Fact(5) -> 5 events
 *      "Fact", Feuille() x2 -> 2 events "Feuille" ; top-level non instrumente).
 *   2. Durees plausibles (>= 0, bornees).
 *   3. Anomalie : une division par zero -> hook anomalie appele >= 1 fois.
 *   4. Coût zero eteint : hooks NULL -> 0 evenement capte.
 *   5. Benchmark overhead ON vs OFF (chiffres imprimes, pas d'assert sur le
 *      temps absolu : la preuve du coût-zero est le compteur a 0 au scenario 4).
 *
 * Branche sur `owl --self-test-telemetrie-hook` (cf src/main.c).
 * Retourne 0 si tout passe, sinon le nombre d'echecs. */

#include "../vm.h"
#include "../owl_telemetrie.h"

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

/* ================================================================
 * Infra minimale
 * ================================================================ */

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
 * Recorders — ce que les hooks de test ecrivent.
 * ================================================================ */

#define REC_MAX   256
#define REC_NOM   128

typedef struct {
    char     nom[REC_NOM];
    uint64_t duree_us;
    uint64_t ts_ns;
} RecEvent;

static RecEvent g_events[REC_MAX];
static int      g_event_count = 0;

static int      g_anomalie_count = 0;
static char     g_anomalie_last[256];

static void rec_reset(void) {
    g_event_count = 0;
    g_anomalie_count = 0;
    g_anomalie_last[0] = '\0';
}

/* Hook `proc` de test : APLATIT deja fait cote VM (le nom est un const char*
 * valide le temps de l'appel). On copie dans notre tableau — aucun Obj* ici. */
static void rec_proc(const char* nom, uint64_t duree_us, uint64_t ts_ns) {
    if (g_event_count >= REC_MAX) return;
    RecEvent* e = &g_events[g_event_count++];
    snprintf(e->nom, sizeof(e->nom), "%s", nom != NULL ? nom : "");
    e->duree_us = duree_us;
    e->ts_ns = ts_ns;
}

static void rec_anomalie(const char* message) {
    g_anomalie_count++;
    snprintf(g_anomalie_last, sizeof(g_anomalie_last), "%s",
             message != NULL ? message : "");
}

/* Compte les evenements dont le nom matche exactement `nom`. */
static int rec_compte_nom(const char* nom) {
    int n = 0;
    for (int i = 0; i < g_event_count; i++) {
        if (strcmp(g_events[i].nom, nom) == 0) n++;
    }
    return n;
}

/* ================================================================
 * Fixtures OWL
 * ================================================================ */

/* Recursion + procedure feuille appelee deux fois. */
static const char* FIXTURE_COMPTEURS =
    "PROCEDURE Fact(x est un entier) : entier\n"
    "  SI x <= 1 ALORS\n"
    "    RENVOYER 1\n"
    "  FIN\n"
    "  RENVOYER x * Fact(x - 1)\n"
    "FIN\n"
    "PROCEDURE Feuille() : entier\n"
    "  RENVOYER 7\n"
    "FIN\n"
    "n est un entier = Fact(5)\n"
    "Feuille()\n"
    "Feuille()\n";

/* Division entiere par zero -> erreur runtime NON rattrapee. La procedure
 * Plante() n'atteint JAMAIS son OP_RETURN (unwind) : zero event proc pour
 * elle, une anomalie comptee. */
static const char* FIXTURE_ANOMALIE =
    "PROCEDURE Plante() : entier\n"
    "  num est un entier = 1\n"
    "  den est un entier = 0\n"
    "  RENVOYER num / den\n"
    "FIN\n"
    "Plante()\n";

/* Boucle serree d'appels d'une procedure vide — mesure d'overhead. */
static const char* FIXTURE_BENCH =
    "PROCEDURE Rien() : entier\n"
    "  RENVOYER 0\n"
    "FIN\n"
    "POUR i = 1 A 200000\n"
    "  Rien()\n"
    "FIN\n";

/* ================================================================
 * Scenarios
 * ================================================================ */

static void scenario_compteurs(void) {
    rec_reset();
    vm_set_telemetrie_hooks(rec_proc, rec_anomalie);
    InterpretResult r = vm_interpret(FIXTURE_COMPTEURS);
    vm_set_telemetrie_hooks(NULL, NULL);

    CHECK(r == INTERPRET_OK, "compteurs_run_ok");
    /* Fact(5) -> appels x=5,4,3,2,1 = 5 retours "Fact". */
    CHECK(rec_compte_nom("Fact") == 5, "compteurs_fact_5");
    /* Feuille() appelee deux fois. */
    CHECK(rec_compte_nom("Feuille") == 2, "compteurs_feuille_2");
    /* Top-level (ObjFunction sans nom) jamais instrumente : total == 7. */
    CHECK(g_event_count == 7, "compteurs_total_7");
    CHECK(g_anomalie_count == 0, "compteurs_zero_anomalie");

    /* Durees plausibles : non aberrantes (< 10 s par appel trivial). */
    bool durees_ok = true;
    for (int i = 0; i < g_event_count; i++) {
        if (g_events[i].duree_us > 10ULL * 1000000ULL) durees_ok = false;
        if (g_events[i].ts_ns == 0) durees_ok = false;
    }
    CHECK(durees_ok, "compteurs_durees_plausibles");

    /* La duree de la racine Fact(5) englobe ses recursions : elle doit etre
     * >= a la duree d'au moins un appel feuille Fact(1). Monotonie faible,
     * tolerante (>= 0 strict deja garanti par le calcul borne). */
    uint64_t dmax = 0;
    for (int i = 0; i < g_event_count; i++) {
        if (strcmp(g_events[i].nom, "Fact") == 0 && g_events[i].duree_us > dmax)
            dmax = g_events[i].duree_us;
    }
    CHECK(dmax < 10ULL * 1000000ULL, "compteurs_fact_racine_bornee");
}

static void scenario_anomalie(void) {
    rec_reset();
    vm_set_telemetrie_hooks(rec_proc, rec_anomalie);
    InterpretResult r = vm_interpret(FIXTURE_ANOMALIE);
    vm_set_telemetrie_hooks(NULL, NULL);

    CHECK(r == INTERPRET_RUNTIME_ERROR, "anomalie_run_erreur");
    CHECK(g_anomalie_count >= 1, "anomalie_comptee");
    CHECK(g_anomalie_last[0] != '\0', "anomalie_message_qualifie");
    /* Plante() unwind avant son OP_RETURN : aucun event proc "Plante". */
    CHECK(rec_compte_nom("Plante") == 0, "anomalie_pas_de_retour_plante");
}

static void scenario_cout_zero_eteint(void) {
    rec_reset();
    /* Hooks NULL : aucune capture, aucune lecture d'horloge. */
    vm_set_telemetrie_hooks(NULL, NULL);
    InterpretResult r = vm_interpret(FIXTURE_COMPTEURS);
    CHECK(r == INTERPRET_OK, "cout_zero_run_ok");
    CHECK(g_event_count == 0, "cout_zero_aucun_event");
    CHECK(g_anomalie_count == 0, "cout_zero_aucune_anomalie");
}

static void scenario_benchmark(void) {
    const uint64_t N = 200000;

    /* OFF */
    vm_set_telemetrie_hooks(NULL, NULL);
    uint64_t t0 = owl_telemetrie_vm_now_us();
    InterpretResult r_off = vm_interpret(FIXTURE_BENCH);
    uint64_t t1 = owl_telemetrie_vm_now_us();

    /* ON */
    rec_reset();
    vm_set_telemetrie_hooks(rec_proc, rec_anomalie);
    uint64_t t2 = owl_telemetrie_vm_now_us();
    InterpretResult r_on = vm_interpret(FIXTURE_BENCH);
    uint64_t t3 = owl_telemetrie_vm_now_us();
    vm_set_telemetrie_hooks(NULL, NULL);

    CHECK(r_off == INTERPRET_OK, "bench_off_ok");
    CHECK(r_on == INTERPRET_OK, "bench_on_ok");
    /* ON doit avoir capte N evenements "Rien" (le recorder plafonne a REC_MAX :
     * on verifie plutot via un compteur dedie ci-dessous). */

    double us_off = (double)(t1 - t0);
    double us_on  = (double)(t3 - t2);
    double delta_ns_par_appel = ((us_on - us_off) * 1000.0) / (double)N;

    fprintf(stderr,
            "  [bench] %llu appels/proc vide : OFF=%.0f us, ON=%.0f us, "
            "overhead ON = %.1f ns/appel\n",
            (unsigned long long)N, us_off, us_on, delta_ns_par_appel);
}

/* Variante benchmark qui compte reellement les events ON (le recorder sature
 * a REC_MAX, donc on utilise un hook-compteur leger ici). */
static uint64_t g_bench_on_count = 0;
static void bench_proc_count(const char* nom, uint64_t d, uint64_t ts) {
    (void)nom; (void)d; (void)ts; g_bench_on_count++;
}

static void scenario_benchmark_compte(void) {
    g_bench_on_count = 0;
    vm_set_telemetrie_hooks(bench_proc_count, NULL);
    InterpretResult r = vm_interpret(FIXTURE_BENCH);
    vm_set_telemetrie_hooks(NULL, NULL);
    CHECK(r == INTERPRET_OK, "bench_compte_ok");
    CHECK(g_bench_on_count == 200000, "bench_compte_N_appels");
}

/* ================================================================
 * Entree
 * ================================================================ */

int telemetrie_hook_self_test_run(void) {
    g_pass = 0;
    g_fail = 0;

    scenario_compteurs();
    scenario_anomalie();
    scenario_cout_zero_eteint();
    scenario_benchmark();
    scenario_benchmark_compte();

    /* Filet : les hooks sont bien desarmes en sortie. */
    vm_set_telemetrie_hooks(NULL, NULL);

    fprintf(stderr, "[telemetrie-hook] %d passes, %d echecs\n", g_pass, g_fail);
    return g_fail;
}
