/*  (support #453) — digue sur la resolvabilite `owl explain` des
 * constructions DSL de la table `PROPS_KIND_CANON_EXTRA` (src/cli_doc.c
 * ~2262) : `ServiceREST`, `OperationHTTP`/`OpérationHTTP`, `CelluleTable`,
 * `blocEtat`/`blocÉtat`, `LibelleEtat`/`LibelléÉtat`, `ImageEtat`/`ImageÉtat`,
 * `CodeBarresEtat`/`CodeBarresÉtat`.
 *
 * Grief d'origine : ces 7 kinds ont une table de proprietes (ui_catalog.c,
 * `register_dsl_props_table`) + de la prose + une presence `--vscode-data`/
 * owl-doc.html (section DSLPROPS, prose brute), mais AUCUN bucket `explain`
 * ne les couvre. `owl explain ServiceREST` repond "symbole ... inconnu" —
 * F1 (VSCode) ne trouve donc rien dessus, alors qu'un vrai widget (Fenêtre)
 * resout. Mesure (coordinator, avant ce ticket) : confirme pour les 7 kinds.
 *
 * Ce scanner verrouille 3 choses par kind, en cle ASCII (zero risque de
 * mojibake argv, cf. note ci-dessous) :
 *   1. `owl explain <kind>` ne renvoie PAS "inconnu" (resout une vraie fiche).
 *   2. La fiche liste au moins une propriete REELLE connue du kind (pas une
 *      coquille vide) — sourcee depuis la table PROPS_* de ui_catalog.c.
 *   3. Le kind apparait dans l'index F1 : une entree ANCREE (DATA[], avant
 *      le marqueur "const DSLPROPS = [") de `--dump-doc-html`, porteuse du
 *      nom du kind — pas seulement en prose dans DSLPROPS (ou ces 7 kinds
 *      sont deja presents aujourd'hui, mais sans fiche F1 cliquable).
 *
 * Couverture accent (CLAUDE.md regle 6, invariant accent-insensible) :
 * pour les 5 kinds qui ont une forme canon accentuee distincte de leur cle
 * ASCII (OperationHTTP, blocEtat, LibelleEtat, ImageEtat, CodeBarresEtat),
 * ce scanner verifie que `owl explain <cle ASCII>` affiche la forme canon
 * ACCENTUEE dans sa sortie (le resolveur CONNAIT l'accent, meme invoque en
 * ASCII). Ce canal est propre : il ne passe jamais un argument accentue via
 * cmd.exe/_popen.
 *
 * HORS SCOPE explicite : passer un ARGUMENT accentue a `owl explain` via
 * cmd.exe/_popen sous Windows est touche par un bug i18n CLI distinct et
 * pre-existant (mojibake argv, cf. ) — pas une question de
 * resolution DSL. Ce scanner ne teste donc PAS `owl explain "OpérationHTTP"`
 * (argument accentue en ligne de commande) ; cette couverture-la vit dans le
 * scan dedie de .
 *
 * Temoin VERT : Fenêtre (widget CONTROL_KINDS, resout deja) — prouve que le
 * scanner discrimine correctement entre une famille qui marche et une qui
 * ne marche pas, plutot que d'etre casse par construction.
 *
 * Boite noire, calque crossref_dslprop_scan.c / internal_native_scan.c.
 * Compile a la volee par tests/cli/doc_lang/run.sh.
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
    size_t cap = 1 << 20, len = 0; /* --dump-doc-html est gros */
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
    /* 2>&1 : "inconnu" part sur stderr, on veut pouvoir l'affirmer absent */
#ifdef _WIN32
    /* cmd.exe : double-guillemets externes pour tolerer un chemin avec espaces. */
    snprintf(cmdline, sizeof(cmdline), "\"\"%s\" %s 2>&1\"", owlBin, args);
#else
    /* sh (POSIX) : les guillemets externes du hack cmd.exe font traiter toute la
     * commande comme UN mot ("not found"). On quote juste le programme. */
    snprintf(cmdline, sizeof(cmdline), "\"%s\" %s 2>&1", owlBin, args);
#endif
    return run_capture(cmdline);
}

/* Deduit la racine du repo depuis le chemin de owl.exe (.../build/owl.exe ->
 * ...) pour localiser le template HTML sans dependre du cwd du scanner. */
static void derive_repo_root(const char* owlBin, char* out, size_t outsz) {
    const char* marker = "/build/";
    const char* p = strstr(owlBin, marker);
    if (p) {
        const char* q;
        while ((q = strstr(p + 1, marker)) != NULL) p = q;
    }
    if (!p) { snprintf(out, outsz, "."); return; }
    size_t len = (size_t)(p - owlBin);
    if (len >= outsz) len = outsz - 1;
    memcpy(out, owlBin, len);
    out[len] = '\0';
}

static char* run_dump_doc_html(const char* owlBin) {
    char root[1024];
    derive_repo_root(owlBin, root, sizeof(root));
    char cmdline[2048];
#ifdef _WIN32
    /* cmd.exe : double-guillemets externes pour tolerer un chemin avec espaces. */
    snprintf(cmdline, sizeof(cmdline),
             "\"\"%s\" --dump-doc-html \"%s/docs/reference/_owl-doc-template.html\" 2>NUL\"",
             owlBin, root);
#else
    /* sh (POSIX) : les guillemets externes du hack cmd.exe font traiter toute la
     * commande comme UN mot ("not found"). On quote juste le programme. */
    snprintf(cmdline, sizeof(cmdline),
             "\"%s\" --dump-doc-html \"%s/docs/reference/_owl-doc-template.html\" 2>/dev/null",
             owlBin, root);
#endif
    return run_capture(cmdline);
}

typedef struct {
    const char* label;      /* pour les messages FAIL */
    const char* asciiKind;  /* cle ASCII (telle qu'acceptee en --cat / DSL)  */
    const char* canonKind;  /* forme canon accentuee UTF-8                  */
    const char* realProp;   /* propriete reelle du catalogue PROPS_* (ASCII) */
} ExtraKind;

static const ExtraKind EXTRA_KINDS[] = {
    { "ServiceREST",    "ServiceREST",    "ServiceREST",                       "UrlBase" },
    { "OperationHTTP",  "OperationHTTP",  "Op\xc3\xa9rationHTTP",              "Chemin" },
    { "CelluleTable",   "CelluleTable",   "CelluleTable",                      "CouleurFond" },
    { "blocEtat",       "blocEtat",       "bloc\xc3\x89tat",                   "Hauteur" },
    { "LibelleEtat",    "LibelleEtat",    "Libell\xc3\xa9\xc3\x89tat",         "Largeur" },
    { "ImageEtat",      "ImageEtat",      "Image\xc3\x89tat",                  "Cadrage" },
    { "CodeBarresEtat", "CodeBarresEtat", "CodeBarres\xc3\x89tat",             "TypeCodeBarres" },
};
#define N_EXTRA_KINDS (sizeof EXTRA_KINDS / sizeof EXTRA_KINDS[0])

/* --- assertions "explain" (checks 1 + 2), sur une forme (ascii ou canon) --- */
static int check_explain_resolves(const char* owlBin, const char* kindArg,
                                   const char* realProp, const char* ctxLabel,
                                   int expectGreen) {
    char args[256];
    snprintf(args, sizeof(args), "explain \"%s\"", kindArg);
    char* out = run_owl(owlBin, args);
    int fails = 0;
    if (!out || !*out) {
        fprintf(stderr, "FAIL: %s : sortie vide pour 'owl %s'\n", ctxLabel, args);
        free(out);
        return 1;
    }

    int isUnknown = strstr(out, "inconnu") != NULL;
    if (expectGreen) {
        /* temoin Fenêtre : doit deja resoudre aujourd'hui */
        if (isUnknown) {
            fprintf(stderr, "FAIL: %s : 'owl %s' renvoie 'inconnu' — le temoin "
                    "cense deja fonctionner ne resout plus (scanner cassé ou "
                    "regression sur les widgets CONTROL_KINDS)\n", ctxLabel, args);
            fails++;
        }
    } else {
        /* check 1 : ne renvoie PAS "inconnu" */
        if (isUnknown) {
            fprintf(stderr, "FAIL: %s : 'owl %s' renvoie 'inconnu' — kind EXTRA "
                    "toujours non resolvable par explain (ticket fix/2616)\n",
                    ctxLabel, args);
            fails++;
        }
    }

    /* check 2 : la fiche liste au moins une propriete reelle du kind */
    if (!strstr(out, realProp)) {
        fprintf(stderr, "FAIL: %s : 'owl %s' ne mentionne pas la propriete "
                "reelle '%s' — fiche absente ou coquille vide\n",
                ctxLabel, args, realProp);
        fails++;
    }

    free(out);
    return fails;
}

/* --- assertion "couverture accent par canal propre" : invoque `owl explain`
 * avec la cle ASCII (zero risque de mojibake argv), et verifie que la forme
 * canon ACCENTUEE apparait dans la sortie. Prouve que le resolveur connait
 * l'accent sans jamais passer d'argument accentue via cmd.exe/_popen
 * (ce dernier canal est hors scope, cf. ). --- */
static int check_explain_shows_canon_accented(const char* owlBin,
                                               const char* asciiKind,
                                               const char* canonKind,
                                               const char* ctxLabel) {
    char args[256];
    snprintf(args, sizeof(args), "explain \"%s\"", asciiKind);
    char* out = run_owl(owlBin, args);
    int fails = 0;
    if (!out || !*out) {
        fprintf(stderr, "FAIL: %s : sortie vide pour 'owl %s'\n", ctxLabel, args);
        free(out);
        return 1;
    }
    if (!strstr(out, canonKind)) {
        fprintf(stderr, "FAIL: %s : 'owl %s' n'affiche pas la forme canon "
                "accentuee '%s' dans sa sortie — le resolveur ne connait pas "
                "l'accent (ticket fix/2616)\n", ctxLabel, args, canonKind);
        fails++;
    }
    free(out);
    return fails;
}

/* --- assertion "index F1" (check 3) : entree ANCREE dans DATA[], avant le
 * marqueur de debut de DSLPROPS (la prose brute, deja presente avant ce
 * ticket, ne compte pas comme index F1 ancre). --- */
static int check_f1_anchored_entry(const char* dumpOut, const char* needleName,
                                    const char* ctxLabel) {
    const char* dslpropsMarker = strstr(dumpOut, "const DSLPROPS = [");
    if (!dslpropsMarker) {
        fprintf(stderr, "FAIL: %s : marqueur \"const DSLPROPS = [\" absent de "
                "--dump-doc-html (template introuvable ou format change ?)\n",
                ctxLabel);
        return 1;
    }

    char needle[128];
    snprintf(needle, sizeof(needle), "\"name\":\"%s\"", needleName);

    /* cherche needle STRICTEMENT avant le marqueur DSLPROPS, donc dans la
     * zone DATA[] (fiches ancrees, cliquables F1), pas dans la prose DSLPROPS */
    const char* hit = strstr(dumpOut, needle);
    while (hit && hit >= dslpropsMarker) {
        /* cherche l'occurrence suivante, au cas improbable ou needleName
         * apparaitrait aussi plus loin dans DSLPROPS avant une occurrence
         * valide dans DATA[] (ne devrait pas arriver, defense simple) */
        hit = strstr(hit + 1, needle);
    }

    if (!hit || hit >= dslpropsMarker) {
        fprintf(stderr, "FAIL: %s : aucune entree ancree \"%s\" dans DATA[] "
                "(avant \"const DSLPROPS = [\") — pas d'index F1 cliquable, "
                "seulement de la prose DSLPROPS\n", ctxLabel, needle);
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    const char* owlBin = (argc > 1) ? argv[1] : "../../build/owl.exe";
    int fails = 0;

    /* --- Temoin VERT : Fenêtre resout deja aujourd'hui (widget CONTROL_KINDS) --- */
    fails += check_explain_resolves(owlBin, "Fenetre", "Largeur",
                                     "temoin Fenetre", /*expectGreen=*/1);

    /* --- Les 7 kinds EXTRA : rouge attendu (feature pas encore implementee) --- */
    char* dumpOut = run_dump_doc_html(owlBin);
    if (!dumpOut || !*dumpOut) {
        fprintf(stderr, "FAIL: sortie vide pour --dump-doc-html\n");
        fails++;
    }

    for (size_t i = 0; i < N_EXTRA_KINDS; i++) {
        const ExtraKind* k = &EXTRA_KINDS[i];

        char ctxAscii[128], ctxCanon[128];
        snprintf(ctxAscii, sizeof(ctxAscii), "%s (forme ASCII)", k->label);
        snprintf(ctxCanon, sizeof(ctxCanon), "%s (forme canon accentuee)", k->label);

        fails += check_explain_resolves(owlBin, k->asciiKind, k->realProp,
                                         ctxAscii, /*expectGreen=*/0);

        if (strcmp(k->asciiKind, k->canonKind) == 0) {
            /* pas d'accent distinct pour ce kind : rien a couvrir cote
             * canal accent, la cle ASCII est deja sa propre forme canon. */
        } else {
            /* couverture accent par canal propre (clé ASCII argv, pas
             * d'argument accentue via cmd.exe — cf. en-tete fichier /
             *  pour le canal argv accentue, hors scope ici). */
            fails += check_explain_shows_canon_accented(owlBin, k->asciiKind,
                                                          k->canonKind, ctxCanon);
        }

        if (dumpOut && *dumpOut) {
            fails += check_f1_anchored_entry(dumpOut, k->asciiKind, k->label);
        }
    }

    free(dumpOut);

    printf("=== fix/2616 resolvabilite explain + index F1 des kinds DSL EXTRA "
           "(ServiceREST/OperationHTTP/CelluleTable/blocEtat/LibelleEtat/"
           "ImageEtat/CodeBarresEtat) ===\n");
    if (fails > 0) {
        printf("RESULT: RED (%d assertion(s) en echec) — kinds EXTRA toujours "
               "non resolvables par explain / absents de l'index F1 ancre\n",
               fails);
        return 1;
    }
    printf("RESULT: GREEN (les 7 kinds EXTRA resolvent par explain, forme "
           "ASCII et canon, et portent une entree F1 ancree)\n");
    return 0;
}
