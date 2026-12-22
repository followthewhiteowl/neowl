// SPDX-License-Identifier: AGPL-3.0-only
/* owl_process_test.c — lancement detache (fire-and-forget) d'owl_process_run.
 *
 * Le mode detache est intestable proprement en OWL : son contrat EST le timing
 * (rendre la main AVANT la fin de l'enfant), et une assertion wall-clock cote
 * scenario serait fragile. On le mesure donc ici, en C, au plus pres de l'API.
 *
 * Programme-cible : l'executable owl lui-meme (toujours present, resolu par
 * owl_module_path), pilote sur un petit script jetable qui patiente ~1 s via
 * Temporise. L'enfant n'etant PAS lance sous `owl test`, Temporise sommeille
 * reellement (pas de court-circuit test unitaire).
 *
 * Deux observables :
 *   - lancement nominal : rc=0, launched=1, pid>0, flux vides, exitCode=0,
 *     timedOut=0, ET l'appel rend la main bien avant la fin du child (marge
 *     large : child ~1000 ms, appel asserte < 600 ms) ;
 *   - programme introuvable en detache : rc=-1, launched=0 (echec propre).
 *
 * Execute via `owl --self-test-process` (cf. main.c). C pur, pas de vm_init :
 * owl_process_run ne touche pas la VM. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../owl_process.h"
#include "../owl_os.h"
#include "fixture_unique.h"

#ifdef _WIN32
  #include <windows.h>
  static long op_now_ms(void) { return (long)GetTickCount64(); }
#else
  #include <time.h>
  static long op_now_ms(void) {
      struct timespec ts;
      clock_gettime(CLOCK_MONOTONIC, &ts);
      return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
  }
#endif

static int g_pass = 0;
static int g_fail = 0;

static void compte(int ok, const char* label, int ligne) {
    if (ok) g_pass++;
    else { g_fail++; fprintf(stderr, "  FAIL [%s] (ligne %d)\n", label, ligne); }
}
#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

/* Dossier temporaire du systeme, en UTF-8 narrow (pour fopen). */
static const char* temp_dir(void) {
#ifdef _WIN32
    const char* t = owl_getenv("TEMP");
    if (!t || !t[0]) t = owl_getenv("TMP");
    return (t && t[0]) ? t : ".";
#else
    const char* t = owl_getenv("TMPDIR");
    return (t && t[0]) ? t : "/tmp";
#endif
}

static char g_sep(void) {
#ifdef _WIN32
    return '\\';
#else
    return '/';
#endif
}

int owl_process_self_test_run(void) {
    printf("== Lancement detache (feat/2730) ==\n");

    char owlPath[1024];
    int n = owl_module_path(owlPath, (int)sizeof(owlPath));
    CHECK(n > 0, "chemin_executable_owl_resolu");
    if (n <= 0) {
        printf("   process detache : %d/%d\n", g_pass, g_pass + g_fail);
        return g_fail;
    }

    /* Script jetable qui patiente ~1 s. Nom unique par PID, pose dans le
     * dossier temporaire du systeme (hors depot : aucun residu a scanner).
     * Prefixe par un point : convention des fixtures temporaires (une entree
     * commencant par '.' est sautee par le walk owl test — garde
     * ce-workdir-isolation), belt-and-suspenders en plus de l'emplacement. */
    char base[64];
    fixture_unique(base, sizeof(base), ".owl_proc_detache_", ".owl");
    char scriptPath[1200];
    snprintf(scriptPath, sizeof(scriptPath), "%s%c%s", temp_dir(), g_sep(), base);

    FILE* f = fopen(scriptPath, "wb");
    CHECK(f != NULL, "script_jetable_cree");
    if (f) {
        fputs("Temporise(\"1s\")\n", f);
        fclose(f);
    }

    /* --- Cas 1 : lancement detache nominal, mesure du temps de retour. --- */
    {
        const char* argv1[1] = { scriptPath };
        OwlProcSpec spec;
        memset(&spec, 0, sizeof(spec));
        spec.program  = owlPath;
        spec.argv     = argv1;
        spec.argc     = 1;
        spec.detached = 1;

        OwlProcResult pr;
        long t0 = op_now_ms();
        int rc = owl_process_run(&spec, &pr);
        long elapsed = op_now_ms() - t0;

        CHECK(rc == 0,            "detache_rc_ok");
        CHECK(pr.launched == 1,   "detache_launched");
        CHECK(pr.pid > 0,         "detache_pid_reel");
        CHECK(pr.exitCode == 0,   "detache_code_retour_zero");
        CHECK(pr.timedOut == 0,   "detache_jamais_expire");
        CHECK(pr.out == NULL,     "detache_aucune_sortie_capturee");
        CHECK(pr.err == NULL,     "detache_aucune_erreur_capturee");
        /* Le child patiente ~1000 ms : l'appel doit rendre la main bien avant.
         * 600 ms de plafond = marge large contre fork/exec/startup, sans jamais
         * recouvrir la fin du child. */
        CHECK(elapsed < 600,      "detache_rend_la_main_avant_la_fin_du_child");

        owl_process_result_free(&pr);
    }

    /* --- Cas 2 : programme introuvable en detache -> echec propre. --- */
    {
        const char* argv2[1] = { "x" };
        OwlProcSpec spec;
        memset(&spec, 0, sizeof(spec));
        spec.program  = "chemin/vers/binaire_owl_proc_zzz_inexistant_detache";
        spec.argv     = argv2;
        spec.argc     = 0;
        spec.detached = 1;

        OwlProcResult pr;
        int rc = owl_process_run(&spec, &pr);
        CHECK(rc == -1,         "detache_introuvable_rc_echec");
        CHECK(pr.launched == 0, "detache_introuvable_pas_de_lancement");
        owl_process_result_free(&pr);
    }

    remove(scriptPath);   /* best-effort : le child a lu le fichier au demarrage */

    printf("   process detache : %d/%d\n", g_pass, g_pass + g_fail);
    return g_fail;
}
