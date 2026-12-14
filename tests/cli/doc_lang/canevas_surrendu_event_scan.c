/*  — l'evenement surRendu/onRender du Champ Canevas (ajoute par
 * ) doit apparaitre dans la section `events_widget` du dump
 * `owl --vscode-data`, comme les autres evenements de champ (surClic...).
 *
 * Symptome (verif plugin VSCode) : la boucle d'export `events_widget` de
 * src/main.c itere une liste de kinds de controle qui OMET
 * OWL_CONTROL_CANEVAS. Or surRendu est enregistre dans le catalogue
 * (src/event_catalog_widgets.c) sous ce kind. Resultat : le plugin VSCode
 * ignore surRendu comme evenement (completion / coloration absentes), alors
 * que la constante evtRendu/evtRender, elle, est bien exposee ailleurs.
 *
 * Ce harness isole la section "events_widget" du dump et verifie qu'elle
 * contient bien l'entree {"canonical":"surRendu","nameEN":"onRender"}.
 * La recherche est scopee a la section events_widget pour ne pas matcher
 * les mentions de surRendu/onRender ailleurs (desc d'une native, etc.).
 *
 * Mutation : retirer OWL_CONTROL_CANEVAS du tableau kinds[] de l'export
 * -> surRendu disparait d'events_widget -> ce test rougit.
 *
 * Boite noire, calque displaymask_saisie_desc_scan.c. Compile a la volee
 * par tests/cli/doc_lang/run.sh. Exit code 0 si present, 1 sinon.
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
    size_t cap = 2097152, len = 0;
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

int main(int argc, char** argv) {
    const char* owlBin = (argc > 1) ? argv[1] : "../../build/owl.exe";

    char cmdline[2048];
#ifdef _WIN32
    /* cmd.exe : double-guillemets externes pour tolerer un chemin avec espaces. */
    snprintf(cmdline, sizeof(cmdline), "\"\"%s\" --vscode-data 2>NUL\"", owlBin);
#else
    /* sh (POSIX) : les guillemets externes du hack cmd.exe font traiter toute la
     * commande comme UN mot ("not found"). On quote juste le programme. */
    snprintf(cmdline, sizeof(cmdline), "\"%s\" --vscode-data 2>/dev/null", owlBin);
#endif
    char* out = run_capture(cmdline);
    if (!out || !*out) {
        fprintf(stderr, "ERREUR: sortie vide (--vscode-data non execute) : %s\n",
                cmdline);
        free(out);
        printf("RESULT: RED — --vscode-data sans sortie\n");
        return 1;
    }

    /* Isole la section "events_widget": [ ... ] (du label a la 1re ']'). */
    const char* sect = strstr(out, "\"events_widget\"");
    if (!sect) {
        fprintf(stderr, "FAIL: section events_widget introuvable dans --vscode-data\n");
        free(out);
        printf("RESULT: RED — section events_widget absente\n");
        return 1;
    }
    const char* open = strchr(sect, '[');
    const char* close = open ? strchr(open, ']') : NULL;
    if (!open || !close) {
        fprintf(stderr, "FAIL: bornes de la section events_widget introuvables\n");
        free(out);
        printf("RESULT: RED — events_widget mal forme\n");
        return 1;
    }

    /* Copie la section bornee pour une recherche scopee (pas de match ailleurs). */
    size_t seclen = (size_t)(close - open) + 1;
    char* section = (char*)malloc(seclen + 1);
    memcpy(section, open, seclen);
    section[seclen] = '\0';

    int fails = 0;
    if (!strstr(section, "\"canonical\":\"surRendu\"")) {
        fprintf(stderr, "FAIL: \"canonical\":\"surRendu\" absent d'events_widget "
                "(kind Canevas non itere par l'export ?)\n");
        fails++;
    }
    if (!strstr(section, "\"nameEN\":\"onRender\"")) {
        fprintf(stderr, "FAIL: \"nameEN\":\"onRender\" absent d'events_widget "
                "(forme EN du surRendu manquante)\n");
        fails++;
    }

    free(section);
    free(out);

    printf("=== fix/2542 surRendu/onRender present dans events_widget ===\n");
    printf("Echecs : %d\n", fails);
    if (fails > 0) {
        printf("RESULT: RED (%d) — l'evenement surRendu du Canevas n'est pas "
               "exporte dans events_widget.\n", fails);
        return 1;
    }
    printf("RESULT: GREEN (surRendu + onRender exposes pour le Canevas)\n");
    return 0;
}
