/* SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception */
/*  — digue sur le rendu des METHODES d'un type composé par
 * `owl explain <Type>` (texte ET --json).
 *
 * Grief d'origine (mesuré pendant ) : `owl explain FichierDisque`
 * ne liste QUE les propriétés (Handle, NomFichier, Taille, Position,
 * FinDeFichier) — AUCUNE méthode, alors que le type porte un jeu complet de
 * méthodes fluent enregistrées via owl_register_method(METHOD_TYPE_FICHIERDISQUE,
 * ...) dans src/stdlib_file.c : .Ouvre/.Lit/.LitLigne/.Écrit/.Ferme/.Cherche…
 * Ces méthodes « pures » (pas de methodBinding déclaratif sur une native
 * globale) sont invisibles de print_methods_for_type, qui n'itère que les
 * methodBindings du registry. Résultat : trou d'outillage doc/hover (c'est ce
 * qui a fait croire que FichierDisque était un stub).
 *
 * Ce scanner verrouille, sur FichierDisque :
 *   TEXTE (owl explain FichierDisque) :
 *     1. une section « Méthodes » apparaît.
 *     2. les formes méthode .Ouvre .Cherche .Lit .Ferme sont listées.
 *   JSON (owl explain FichierDisque --json) :
 *     3. une clé "methods" est présente.
 *     4. les noms Ouvre, Cherche, Lit y figurent.
 *
 * Témoin de non-régression implicite : la section « Propriétés » (Handle)
 * reste présente — on AJOUTE les méthodes, on ne remplace pas.
 *
 * Boîte noire, calqué sur dslprop_explain_resolvable_scan.c. Compilé à la
 * volée par tests/cli/doc_lang/run.sh. Exit code : 0 si tout tient, 1 sinon.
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
    size_t cap = 1 << 18, len = 0;
    char* buf = (char*)malloc(cap);
    if (!buf) { PCLOSE(fp); return NULL; }
    buf[0] = '\0';
    char chunk[8192];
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

static int expect_contains(const char* haystack, const char* needle,
                           const char* ctx) {
    if (!haystack || !strstr(haystack, needle)) {
        fprintf(stderr, "FAIL: %s : '%s' absent de la sortie\n", ctx, needle);
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    const char* owlBin = (argc > 1) ? argv[1] : "../../build/owl.exe";
    int fails = 0;

    /* ---- TEXTE : owl explain FichierDisque ----
     * IMPORTANT : la section « Exemples » contient du code (f.Ouvre(),
     * f2.LitLigne()…) où .Ouvre/.Lit/.Ferme apparaissent par coïncidence.
     * On tronque donc la sortie AVANT « Exemples » pour que les assertions
     * de méthode portent bien sur la section « Méthodes » (entre Propriétés
     * et Exemples), pas sur le listing des scénarios. */
    char* txt = run_owl(owlBin, "explain \"FichierDisque\"");
    if (!txt || !*txt) {
        fprintf(stderr, "FAIL: sortie vide pour 'owl explain FichierDisque'\n");
        fails++;
    } else {
        /* témoin : les propriétés restent présentes (on ajoute, on ne remplace pas) */
        fails += expect_contains(txt, "Handle", "texte/propriétés témoin");

        /* Tronque juste avant « Exemples » (header de section scénarios). */
        char* ex = strstr(txt, "Exemples");
        if (ex) *ex = '\0';

        /* section Méthodes + formes méthode (ASCII, FR-canon first) */
        fails += expect_contains(txt, "thodes", "texte/section Méthodes"); /* Mé(thodes) */
        fails += expect_contains(txt, ".Ouvre", "texte/méthode .Ouvre");
        fails += expect_contains(txt, ".Cherche", "texte/méthode .Cherche");
        fails += expect_contains(txt, ".Lit", "texte/méthode .Lit");
        fails += expect_contains(txt, ".Ferme", "texte/méthode .Ferme");
    }
    free(txt);

    /* ---- JSON : owl explain FichierDisque --json ---- */
    char* js = run_owl(owlBin, "explain \"FichierDisque\" --json");
    if (!js || !*js) {
        fprintf(stderr, "FAIL: sortie vide pour 'owl explain FichierDisque --json'\n");
        fails++;
    } else {
        fails += expect_contains(js, "\"methods\"", "json/clé methods");
        fails += expect_contains(js, "\"Ouvre\"", "json/nom Ouvre");
        fails += expect_contains(js, "\"Cherche\"", "json/nom Cherche");
        fails += expect_contains(js, "\"Lit\"", "json/nom Lit");
    }
    free(js);

    printf("=== fix/2697 méthodes d'un type composé dans owl explain "
           "(texte + json, FichierDisque) ===\n");
    if (fails > 0) {
        printf("RESULT: RED (%d assertion(s) en échec) — méthodes du type "
               "absentes du rendu explain\n", fails);
        return 1;
    }
    printf("RESULT: GREEN (section Méthodes + clé methods présentes)\n");
    return 0;
}
