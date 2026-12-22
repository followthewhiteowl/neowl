/*  — digue sur la reecriture CLI des cross-refs fiche->fiche.
 *
 * `owl learn <fiche>` rend le markdown embarque. Les fiches se citent entre
 * elles par nom de fichier `.md` (`24_projet.md`, `[texte](NN_slug.md)`) : c'est
 * bon dans le viewer (liens cliquables) mais trompeur en CLI — aucun fichier
 * `.md` n'existe sur la machine de l'utilisateur (support #461 : recherche
 * infructueuse de `24_projet.md`). Le rendu terminal doit reecrire ces renvois
 * vers la commande reellement tapable `owl learn <alias>`.
 *
 * Ce scanner verrouille, en invoquant le VRAI owl.exe :
 *
 *   1. `learn packaging` -> plus aucun `24_projet.md` litteral, et la forme
 *      CLI `owl learn projet` presente (span inline `` `24_projet.md` ``
 *      reecrit). Ferme support #461.
 *   2. `learn rest` -> plus de lien markdown litteral `](24_projet.md)`, forme
 *      CLI `(owl learn projet)` presente (variante lien `[label](NN_slug.md)`).
 *   3. Anti-regression : un token NON-fiche (`projet.owl`, qui n'est pas une
 *      cross-ref `.md`) reste intact dans la sortie de `learn packaging`.
 *
 * Harness boite noire compile a la volee par tests/cli/doc_lang/run.sh
 * (calque cli_learn_lang_scan.c). Invoque le VRAI owl.exe (chemin en argv[1]).
 *
 * Exit code : 0 si toutes les assertions tiennent, 1 sinon.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define POPEN _popen
#define PCLOSE _pclose
#else
#define POPEN popen
#define PCLOSE pclose
#endif

static char* run_capture(const char* cmdline) {
    FILE* fp = POPEN(cmdline, "r");
    if (!fp) return NULL;
    size_t cap = 65536, len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) { PCLOSE(fp); return NULL; }
    buf[0] = '\0';
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (len + n + 1 > cap) {
            cap = (cap + n + 1) * 2;
            buf = (char*)realloc(buf, cap);
        }
        memcpy(buf + len, chunk, n);
        len += n;
        buf[len] = '\0';
    }
    PCLOSE(fp);
    return buf;
}

static char* run_owl(const char* owlBin, const char* args) {
    char cmdline[1024];
#ifdef _WIN32
    snprintf(cmdline, sizeof(cmdline), "\"\"%s\" %s 2>&1\"", owlBin, args);
#else
    snprintf(cmdline, sizeof(cmdline), "\"%s\" %s 2>&1", owlBin, args);
#endif
    return run_capture(cmdline);
}

static int must_contain(const char* out, const char* needle, const char* ctx) {
    if (strstr(out, needle)) return 0;
    fprintf(stderr, "FAIL: %s : attendu present mais absent : %s\n", ctx, needle);
    return 1;
}

static int must_not_contain(const char* out, const char* needle, const char* ctx) {
    if (!strstr(out, needle)) return 0;
    fprintf(stderr, "FAIL: %s : residu interdit trouve : %s\n", ctx, needle);
    return 1;
}

int main(int argc, char** argv) {
    const char* owlBin = (argc > 1) ? argv[1] : "../../build/owl.exe";
    int fails = 0;

    /* --- 1. learn packaging : span inline `24_projet.md` -> `owl learn projet` --- */
    {
        char* out = run_owl(owlBin, "learn packaging");
        if (!out || !*out) {
            fprintf(stderr, "FAIL: sortie vide pour 'learn packaging'\n");
            fails++;
        } else {
            const char* ctx = "learn packaging";
            fails += must_not_contain(out, "24_projet.md", ctx);
            fails += must_contain(out, "owl learn projet", ctx);
            /* --- 3. Anti-regression : projet.owl (non-fiche) intact --- */
            fails += must_contain(out, "projet.owl", ctx);
        }
        free(out);
    }

    /* --- 2. learn rest : lien [label](24_projet.md) -> label (owl learn projet) --- */
    {
        char* out = run_owl(owlBin, "learn rest");
        if (!out || !*out) {
            fprintf(stderr, "FAIL: sortie vide pour 'learn rest'\n");
            fails++;
        } else {
            const char* ctx = "learn rest";
            fails += must_not_contain(out, "](24_projet.md)", ctx);
            fails += must_not_contain(out, "24_projet.md", ctx);
            fails += must_contain(out, "(owl learn projet)", ctx);
        }
        free(out);
    }

    printf("=== fix/2735 reecriture CLI des cross-refs fiche->fiche ===\n");
    if (fails > 0) {
        printf("RESULT: RED (%d assertion(s) en echec)\n", fails);
        return 1;
    }
    printf("RESULT: GREEN (cross-refs .md reecrites en 'owl learn <alias>')\n");
    return 0;
}
