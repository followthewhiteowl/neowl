/* Navigabilite de la propriete de widget `..Plan` (plan de fenetre) dans
 * l'aide HTML generee. Historiquement  (support #439).
 *
 * Historique / re-scope (, decision dev option A) :  avait
 * fait ressortir `..Plan` dans la page "Nouveautes" via une exclusion
 * deliberee de la baseline doc (tools/doc_fiches_baseline.tsv). Ce rattrapage
 * 1.7.0->1.8.0 est OBSOLETE : la release 1.10.0 a re-gele la baseline, `..Plan`
 * y est desormais legitimement presente -> ce n'est plus une "nouveaute".
 * L'assertion NOVELTIES correspondante dependait d'un etat de baseline par
 * nature transitoire (piege anticipe par le reviewer ) et a donc ete
 * RETIREE.
 *
 * Ce qui RESTE verifie, durable et independant de toute baseline : la propriete
 * `..Plan` est enumeree dans le catalogue de proprietes de l'aide HTML
 * (DSLPROPS) sous ses DEUX formes canoniques FR `..Plan` / EN `..Plane`
 * (invariant bilingue, Regle 6). Rouge si le generateur doc-html cesse
 * d'emettre la propriete ou son alias EN.
 *
 * Boite noire sur la sortie reelle de `--dump-doc-html` (meme generateur que
 * la page livree). */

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
    size_t cap = 262144, len = 0;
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

static void derive_template(const char* owlBin, char* out, size_t outsz) {
    char root[1024];
    snprintf(root, sizeof(root), "%s", owlBin);
    for (int seg = 0; seg < 2; seg++) {
        char* slash = NULL;
        for (char* q = root; *q; q++) if (*q == '/' || *q == '\\') slash = q;
        if (!slash) { root[0] = '\0'; break; }
        *slash = '\0';
    }
    if (root[0])
        snprintf(out, outsz, "%s/docs/reference/_owl-doc-template.html", root);
    else
        snprintf(out, outsz, "docs/reference/_owl-doc-template.html");
}

int main(int argc, char** argv) {
    const char* owlBin = (argc > 1) ? argv[1] : "../../build/owl.exe";

    char tpl[1200];
    derive_template(owlBin, tpl, sizeof(tpl));

    char cmdline[3072];
#ifdef _WIN32
    snprintf(cmdline, sizeof(cmdline),
             "\"\"%s\" --dump-doc-html \"%s\" 2>NUL\"", owlBin, tpl);
#else
    snprintf(cmdline, sizeof(cmdline),
             "\"%s\" --dump-doc-html \"%s\" 2>/dev/null", owlBin, tpl);
#endif
    char* out = run_capture(cmdline);
    if (!out || !*out) {
        fprintf(stderr, "ERREUR: sortie vide (dump-doc-html non execute) : %s\n",
                cmdline);
        free(out);
        printf("RESULT: RED — dump-doc-html sans sortie (template: %s)\n", tpl);
        return 1;
    }

    int fails = 0;

    /* Navigable FR ..Plan ET EN ..Plane (invariant bilingue) dans le catalogue
     * de proprietes de l'aide HTML generee. Prouve aussi que le generateur
     * enumere bien les proprietes de widget (sinon Plan serait absente). */
    if (strstr(out, "\"n\":\"Plan\",\"en\":\"Plane\"") != NULL) {
        printf("  OK  DSLPROPS porte la propriete Plan avec alias EN Plane\n");
    } else {
        fprintf(stderr, "FAIL: `\"n\":\"Plan\",\"en\":\"Plane\"` absent de DSLPROPS "
                "(propriete Plan non navigable sous sa forme EN ..Plane)\n");
        fails++;
    }

    free(out);

    printf("=== propriete ..Plan/..Plane navigable bilingue dans l'aide HTML ===\n");
    printf("Echecs : %d\n", fails);
    if (fails > 0) {
        printf("RESULT: RED (%d)\n", fails);
        return 1;
    }
    printf("RESULT: GREEN (..Plan/..Plane presente dans DSLPROPS)\n");
    return 0;
}
