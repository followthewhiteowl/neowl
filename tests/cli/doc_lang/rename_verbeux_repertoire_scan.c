/*  — verrou RED->GREEN du rename verbeux de la famille repertoire
 * : `fRep*` -> `fRepertoire*` (FR), `Dir` -> `Directory` en place
 * (EN), + `fDeplace` -> `fDeplaceFichier` / `fMove` -> `fMoveFile`.
 *
 * Verrouille, pour les 15 paires du mapping , via `owl explain` :
 *   1. La forme FR cible verbeuse resout (pas "inconnu").
 *   2. La fiche de la forme FR cible affiche bien la forme canon ACCENTUEE
 *      (`fR\xc3\xa9pertoireCr\xc3\xa9e`, pas juste son alias sans accent).
 *   3. La forme EN cible verbeuse resout (pas "inconnu").
 *   4. L'ancienne forme FR courte a DISPARU (doit repondre "inconnu").
 *   5. L'ancienne forme EN courte a DISPARU (doit repondre "inconnu").
 *
 * Etat attendu AUJOURD'HUI (avant impl) : ROUGE partout — les 15 cibles
 * verbeuses (FR+EN) n'existent pas encore (checks 1/2/3 FAIL, "inconnu"), et
 * les 15 paires d'anciennes formes courtes (FR+EN) resolvent toujours
 * (checks 4/5 FAIL, ne repondent pas "inconnu").
 *
 * Mojibake argv : `owl explain` via cmd.exe/_popen mojibake un
 * ARGUMENT accentue passe en ligne de commande sous Windows. Ce scanner ne
 * passe donc QUE des cles ASCII en argument (cf. EXTRA_KINDS pattern de
 * dslprop_explain_resolvable_scan.c) — la forme FR cible est resolue via sa
 * cle ASCII deaccentuee (`fRepertoireCree`), jamais via son accent direct
 * en argv. Le check de forme canon accentuee (2) ne lit l'accent que dans
 * la SORTIE (stdout/stderr captures), jamais en argument — canal propre,
 * zero risque de mojibake. Les litteraux UTF-8 cote C utilisent des
 * \xNN pour eviter toute question d'encodage source.
 *
 * Boite noire, calque dslprop_explain_resolvable_scan.c. Compile a la volee
 * par tests/cli/doc_lang/run.sh. Exit code : 0 si toutes les assertions
 * tiennent, 1 sinon.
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
    size_t cap = 1 << 16, len = 0;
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
    /* 2>&1 : "inconnu" part sur stderr, on veut pouvoir l'affirmer present/absent */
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

typedef struct {
    const char* label;        /* pour les messages FAIL */
    const char* oldFrAscii;   /* ancienne forme FR courte (ASCII), doit disparaitre */
    const char* newFrAscii;   /* forme FR cible verbeuse, cle ASCII (argv propre)   */
    const char* newFrCanon;   /* forme FR cible verbeuse, canon accentuee UTF-8     */
    const char* oldEnAscii;   /* ancienne forme EN courte, doit disparaitre         */
    const char* newEnAscii;   /* forme EN cible verbeuse                            */
} RenamePair;

static const RenamePair PAIRS[] = {
    { "fRepCopie->fRepertoireCopie",
      "fRepCopie", "fRepertoireCopie", "fR\xc3\xa9pertoireCopie",
      "fCopyDir", "fCopyDirectory" },
    { "fRepCree->fRepertoireCree",
      "fRepCree", "fRepertoireCree", "fR\xc3\xa9pertoireCr\xc3\xa9" "e",
      "fMakeDir", "fMakeDirectory" },
    { "fRepDonneesCommun->fRepertoireDonneesCommun",
      "fRepDonneesCommun", "fRepertoireDonneesCommun",
      "fR\xc3\xa9pertoireDonn\xc3\xa9" "esCommun",
      "fDataDirCommon", "fDataDirectoryCommon" },
    { "fRepDonneesUtilisateur->fRepertoireDonneesUtilisateur",
      "fRepDonneesUtilisateur", "fRepertoireDonneesUtilisateur",
      "fR\xc3\xa9pertoireDonn\xc3\xa9" "esUtilisateur",
      "fDataDirUser", "fDataDirectoryUser" },
    { "fRepEnCours->fRepertoireEnCours",
      "fRepEnCours", "fRepertoireEnCours", "fR\xc3\xa9pertoireEnCours",
      "fCurrentDir", "fCurrentDirectory" },
    { "fRepExe->fRepertoireExe",
      "fRepExe", "fRepertoireExe", "fR\xc3\xa9pertoireExe",
      "fExeDir", "fExeDirectory" },
    { "fRepExiste->fRepertoireExiste",
      "fRepExiste", "fRepertoireExiste", "fR\xc3\xa9pertoireExiste",
      "fDirExist", "fDirectoryExist" },
    { "fRepGlobalCommun->fRepertoireGlobalCommun",
      "fRepGlobalCommun", "fRepertoireGlobalCommun",
      "fR\xc3\xa9pertoireGlobalCommun",
      "fGlobalDirCommon", "fGlobalDirectoryCommon" },
    { "fRepGlobalUtilisateur->fRepertoireGlobalUtilisateur",
      "fRepGlobalUtilisateur", "fRepertoireGlobalUtilisateur",
      "fR\xc3\xa9pertoireGlobalUtilisateur",
      "fGlobalDirUser", "fGlobalDirectoryUser" },
    { "fRepParent->fRepertoireParent",
      "fRepParent", "fRepertoireParent", "fR\xc3\xa9pertoireParent",
      "fParentDir", "fParentDirectory" },
    { "fRepSelecteur->fRepertoireSelecteur",
      "fRepSelecteur", "fRepertoireSelecteur",
      "fR\xc3\xa9pertoireS\xc3\xa9lecteur",
      "fSelectDir", "fSelectDirectory" },
    { "fRepSupprime->fRepertoireSupprime",
      "fRepSupprime", "fRepertoireSupprime", "fR\xc3\xa9pertoireSupprime",
      "fRemoveDir", "fRemoveDirectory" },
    { "fRepTaille->fRepertoireTaille",
      "fRepTaille", "fRepertoireTaille", "fR\xc3\xa9pertoireTaille",
      "fDirSize", "fDirectorySize" },
    { "fRepTemp->fRepertoireTemp",
      "fRepTemp", "fRepertoireTemp", "fR\xc3\xa9pertoireTemp",
      "fTempDir", "fTempDirectory" },
    { "fDeplace->fDeplaceFichier",
      "fDeplace", "fDeplaceFichier", "fD\xc3\xa9placeFichier",
      "fMove", "fMoveFile" },
};
#define N_PAIRS (sizeof PAIRS / sizeof PAIRS[0])

/* check 1/3 : la forme cible (FR cle ASCII ou EN) doit resoudre (pas "inconnu") */
static int check_target_resolves(const char* owlBin, const char* targetAscii,
                                  const char* ctxLabel) {
    char args[128];
    snprintf(args, sizeof(args), "explain %s", targetAscii);
    char* out = run_owl(owlBin, args);
    int fails = 0;
    if (!out || !*out) {
        fprintf(stderr, "FAIL: %s : sortie vide pour 'owl %s'\n", ctxLabel, args);
        free(out);
        return 1;
    }
    if (strstr(out, "inconnu")) {
        fprintf(stderr, "FAIL: %s : 'owl %s' renvoie 'inconnu' — forme cible "
                "verbeuse pas encore implementee (feat/2691, attendu ROUGE "
                "avant impl)\n", ctxLabel, args);
        fails++;
    }
    free(out);
    return fails;
}

/* check 2 : la fiche FR cible (resolue via sa cle ASCII) affiche la forme
 * canon ACCENTUEE dans sa sortie — canal propre (accent lu en sortie, jamais
 * en argument argv, cf. entete fichier / ). */
static int check_target_shows_canon_accented(const char* owlBin,
                                              const char* targetAscii,
                                              const char* canonUtf8,
                                              const char* ctxLabel) {
    char args[128];
    snprintf(args, sizeof(args), "explain %s", targetAscii);
    char* out = run_owl(owlBin, args);
    int fails = 0;
    if (!out || !*out) {
        fprintf(stderr, "FAIL: %s : sortie vide pour 'owl %s'\n", ctxLabel, args);
        free(out);
        return 1;
    }
    if (!strstr(out, canonUtf8)) {
        fprintf(stderr, "FAIL: %s : 'owl %s' n'affiche pas la forme canon "
                "accentuee attendue — forme cible pas encore implementee "
                "(feat/2691, attendu ROUGE avant impl)\n", ctxLabel, args);
        fails++;
    }
    free(out);
    return fails;
}

/* check 4/5 : l'ancienne forme courte (FR ou EN) doit avoir DISPARU, donc
 * repondre "inconnu" apres le rename. */
static int check_old_form_gone(const char* owlBin, const char* oldAscii,
                                const char* ctxLabel) {
    char args[128];
    snprintf(args, sizeof(args), "explain %s", oldAscii);
    char* out = run_owl(owlBin, args);
    int fails = 0;
    if (!out || !*out) {
        fprintf(stderr, "FAIL: %s : sortie vide pour 'owl %s'\n", ctxLabel, args);
        free(out);
        return 1;
    }
    if (!strstr(out, "inconnu")) {
        fprintf(stderr, "FAIL: %s : 'owl %s' resout encore — ancienne forme "
                "courte toujours presente (feat/2691, attendu ROUGE avant "
                "impl : le rename n'a pas encore retire l'alias court)\n",
                ctxLabel, args);
        fails++;
    }
    free(out);
    return fails;
}

int main(int argc, char** argv) {
    const char* owlBin = (argc > 1) ? argv[1] : "../../build/owl.exe";
    int fails = 0;

    for (size_t i = 0; i < N_PAIRS; i++) {
        const RenamePair* p = &PAIRS[i];

        char ctxFrTarget[160], ctxFrCanon[160], ctxEnTarget[160];
        char ctxFrOld[160], ctxEnOld[160];
        snprintf(ctxFrTarget, sizeof(ctxFrTarget), "%s (FR cible resout)", p->label);
        snprintf(ctxFrCanon, sizeof(ctxFrCanon), "%s (FR cible, canon accentue)", p->label);
        snprintf(ctxEnTarget, sizeof(ctxEnTarget), "%s (EN cible resout)", p->label);
        snprintf(ctxFrOld, sizeof(ctxFrOld), "%s (FR ancienne forme disparue)", p->label);
        snprintf(ctxEnOld, sizeof(ctxEnOld), "%s (EN ancienne forme disparue)", p->label);

        fails += check_target_resolves(owlBin, p->newFrAscii, ctxFrTarget);
        fails += check_target_shows_canon_accented(owlBin, p->newFrAscii,
                                                     p->newFrCanon, ctxFrCanon);
        fails += check_target_resolves(owlBin, p->newEnAscii, ctxEnTarget);
        fails += check_old_form_gone(owlBin, p->oldFrAscii, ctxFrOld);
        fails += check_old_form_gone(owlBin, p->oldEnAscii, ctxEnOld);
    }

    printf("=== feat/2691 verrou rename verbeux famille repertoire (ADR_0281) : "
           "15 paires fRep*->fRepertoire* / Dir->Directory / fDeplace->"
           "fDeplaceFichier ===\n");
    if (fails > 0) {
        printf("RESULT: RED (%d assertion(s) en echec) — rename pas encore "
               "applique (attendu avant impl)\n", fails);
        return 1;
    }
    printf("RESULT: GREEN (les 15 formes cibles FR+EN resolvent avec leur "
           "forme canon accentuee, les anciennes formes courtes FR+EN ont "
           "disparu)\n");
    return 0;
}
