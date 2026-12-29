// SPDX-License-Identifier: AGPL-3.0-only
/* owl_temp_file_test.c — helper temp securise (, CWE-377).
 *
 * render_etat_codebarre / render_etat_image (stdlib_pdf.c) construisaient un
 * chemin temp PREVISIBLE (adresse pointeur + pid) puis l'ecrivaient via
 * fopen "wb" sans O_EXCL ni O_NOFOLLOW -> un symlink pre-plante au chemin
 * devine redirige l'ecriture (CWE-377, attaquant local POSIX sur /tmp
 * partage). Le fix introduit un helper owl_os unique :
 *
 *   bool owl_fichier_temp_cree(const char* prefixe, const char* ext,
 *                              char* out_chemin, size_t cap);
 *
 * Contrat : nom imprevisible (pas de derive triviale type pid/pointeur) +
 * creation atomique exclusive (la cible ne doit jamais etre ecrasee —
 * O_EXCL|O_NOFOLLOW POSIX, CREATE_NEW Windows cote implementer).
 *
 * Ce self-test verifie le coeur de la mitigation :
 *   - imprevisibilite : N appels successifs -> N chemins distincts, aucun ne
 *     contient le pid nu du process (le defaut historique etait devinable
 *     en connaissant juste le pid) ;
 *   - non-ecrasement : N creations successives ne collisionnent jamais sur
 *     le meme fichier (marqueur ecrit dans chacune, tous relus intacts a la
 *     fin — si une creation avait silencieusement ecrase une precedente, un
 *     marqueur serait perdu) ;
 *   - round-trip : chaque fichier cree est reellement ouvrable en ecriture,
 *     relisible, puis supprimable (pas de fuite de fichiers temp).
 *
 * Volontairement HORS SCOPE ici (documente, pas une tautologie) : le refus
 * explicite d'un symlink PRE-PLANTE exactement au chemin cible (O_NOFOLLOW).
 * Le nom genere est imprevisible par construction — c'est precisement le
 * point du fix — donc on ne peut pas planter un symlink AVANT l'appel sans
 * connaitre le nom a l'avance, ce qui annulerait la garantie testee. Un test
 * dedie necessiterait un hook interne a seed deterministe (hors contrat
 * d'API de ce ticket) ou la lecture du schema de nommage exact choisi par
 * l'implementer. A la charge de l'implementer : si son algorithme expose un
 * point d'injection testable, un test O_NOFOLLOW peut s'ajouter en
 * complement sans modifier ce fichier.
 *
 * Execute via `owl --self-test-temp-file-cree` (cf. main.c). C pur, pas de
 * vm_init : owl_fichier_temp_cree ne touche pas la VM.
 *
 * ROUGE ATTENDU tant que le helper n'existe pas : erreur de LINK (symbole
 * owl_fichier_temp_cree indefini), pas une erreur de syntaxe de ce fichier
 * (cf. , owl_test_writer). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <time.h>

#ifdef _WIN32
  #include <process.h>
  #define owl_tft_pid() ((long)_getpid())
#else
  #include <unistd.h>
  #define owl_tft_pid() ((long)getpid())
#endif

#include "../owl_os.h"

/* Prototype du helper attendu. Pas encore declare dans owl_os.h
 * tant que l'implementer ne l'a pas ajoute — declare ici pour que CE fichier
 * compile seul ; c'est le LINK final qui echouera (symbole absent) jusqu'a
 * l'impl du helper dans owl_os.c. */
extern bool owl_fichier_temp_cree(const char* prefixe, const char* ext,
                                   char* out_chemin, size_t cap);

/* Variante NOM-SEUL (, site fFichierTemp) : genere un chemin temp
 * imprevisible SANS creer le fichier (contrat WL de fFichierTemp — « produit
 * un chemin mais ne cree pas »). Reutilise la meme primitive CSPRNG que
 * owl_fichier_temp_cree. Declare ici pour que CE fichier compile seul ; le
 * LINK echoue (symbole absent) tant que l'implementer n'a pas ajoute la
 * fonction dans owl_os.c. */
extern bool owl_fichier_temp_nom(const char* dir, const char* prefixe,
                                 const char* ext, char* out_chemin, size_t cap);

static int g_pass = 0;
static int g_fail = 0;

static void compte(int ok, const char* label, int ligne) {
    if (ok) g_pass++;
    else { g_fail++; fprintf(stderr, "  FAIL [%s] (ligne %d)\n", label, ligne); }
}
#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

#define OWL_TFT_N 8

int owl_temp_file_self_test_run(void) {
    printf("== Temp PNG securise : nom imprevisible + creation exclusive (fix/2886) ==\n");

    char paths[OWL_TFT_N][1024];
    for (int i = 0; i < OWL_TFT_N; i++) paths[i][0] = '\0';

    for (int i = 0; i < OWL_TFT_N; i++) {
        bool ok = owl_fichier_temp_cree("owl_tft_test", "png", paths[i], sizeof(paths[i]));
        CHECK(ok, "creation_reussie");
        if (!ok) paths[i][0] = '\0';
    }

    /* --- Imprevisibilite : N chemins tous distincts. --- */
    int tous_distincts = 1;
    for (int i = 0; i < OWL_TFT_N && tous_distincts; i++) {
        if (!paths[i][0]) continue;
        for (int j = i + 1; j < OWL_TFT_N; j++) {
            if (!paths[j][0]) continue;
            if (strcmp(paths[i], paths[j]) == 0) { tous_distincts = 0; break; }
        }
    }
    CHECK(tous_distincts, "chemins_tous_distincts");

    /* Le nom ne doit pas se reduire au pid nu du process : c'est exactement
     * le defaut CWE-377 corrige ("%p_%d" -> previsible en connaissant juste
     * le pid, visible de tout utilisateur local via /proc ou tasklist). */
    char pidStr[32];
    snprintf(pidStr, sizeof(pidStr), "%ld", owl_tft_pid());
    int aucun_pid_nu = 1;
    for (int i = 0; i < OWL_TFT_N; i++) {
        if (paths[i][0] && strstr(paths[i], pidStr) != NULL) { aucun_pid_nu = 0; break; }
    }
    CHECK(aucun_pid_nu, "nom_ne_contient_pas_le_pid_nu");

    /* --- Non-ecrasement : marqueur distinct dans chaque fichier, tous
     * relus intacts a la fin (preuve indirecte d'exclusivite : si deux
     * creations avaient pointe sur le meme fichier, un marqueur serait
     * perdu). Couvre aussi le round-trip ecriture/lecture. --- */
    for (int i = 0; i < OWL_TFT_N; i++) {
        if (!paths[i][0]) continue;
        FILE* f = owl_fopen(paths[i], "wb");
        CHECK(f != NULL, "fichier_ouvrable_en_ecriture");
        if (f) {
            fprintf(f, "marqueur_%d", i);
            fclose(f);
        }
    }
    int marqueurs_intacts = 1;
    for (int i = 0; i < OWL_TFT_N; i++) {
        if (!paths[i][0]) continue;
        FILE* f = owl_fopen(paths[i], "rb");
        if (!f) { marqueurs_intacts = 0; continue; }
        char buf[64] = {0};
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        char attendu[32];
        snprintf(attendu, sizeof(attendu), "marqueur_%d", i);
        if (n == 0 || strcmp(buf, attendu) != 0) marqueurs_intacts = 0;
    }
    CHECK(marqueurs_intacts, "aucun_fichier_ecrase_par_un_autre");

    /* Cleanup : pas de fuite de fichiers temp. */
    for (int i = 0; i < OWL_TFT_N; i++) {
        if (paths[i][0]) owl_remove(paths[i]);
    }

    /* ── Variante NOM-SEUL (, fFichierTemp) ──────────────────────────
     * Contrat WL : produit un chemin imprevisible mais NE CREE PAS le fichier.
     * Le defaut historique etait time(NULL)+compteur (devinable). On verifie :
     *   - imprevisibilite : N appels -> N chemins distincts ;
     *   - aucun composant previsible (pid nu NI time() courant en decimal) ;
     *   - NON-CREATION : aucun des chemins ne correspond a un fichier existant
     *     juste apres l'appel (le contrat « ne cree pas » est preserve) ;
     *   - temoin : le chemin rendu reste utilisable par l'appelant (creation +
     *     relecture OK). */
    printf("== Temp NOM-SEUL : imprevisible + non-creation (fix/2889 fFichierTemp) ==\n");

    char noms[OWL_TFT_N][1024];
    for (int i = 0; i < OWL_TFT_N; i++) noms[i][0] = '\0';
    for (int i = 0; i < OWL_TFT_N; i++) {
        bool ok = owl_fichier_temp_nom(NULL, "owl_tftn_test", "tmp",
                                       noms[i], sizeof(noms[i]));
        CHECK(ok, "nom_genere_reussi");
        if (!ok) noms[i][0] = '\0';
    }

    int noms_distincts = 1;
    for (int i = 0; i < OWL_TFT_N && noms_distincts; i++) {
        if (!noms[i][0]) continue;
        for (int j = i + 1; j < OWL_TFT_N; j++) {
            if (!noms[j][0]) continue;
            if (strcmp(noms[i], noms[j]) == 0) { noms_distincts = 0; break; }
        }
    }
    CHECK(noms_distincts, "noms_tous_distincts");

    /* Ni le pid nu ni le time() courant en decimal ne doivent apparaitre :
     * c'est exactement le pattern previsible (time(NULL)+compteur) corrige. */
    char timeStr[32];
    snprintf(timeStr, sizeof(timeStr), "%lld", (long long)time(NULL));
    int aucun_token_previsible = 1;
    for (int i = 0; i < OWL_TFT_N; i++) {
        if (!noms[i][0]) continue;
        if (strstr(noms[i], pidStr) != NULL) { aucun_token_previsible = 0; break; }
        if (strstr(noms[i], timeStr) != NULL) { aucun_token_previsible = 0; break; }
    }
    CHECK(aucun_token_previsible, "nom_sans_pid_ni_time_previsible");

    /* Non-creation : le fichier ne doit PAS exister juste apres la generation. */
    int aucun_cree = 1;
    for (int i = 0; i < OWL_TFT_N; i++) {
        if (!noms[i][0]) continue;
        FILE* chk = owl_fopen(noms[i], "rb");
        if (chk != NULL) { aucun_cree = 0; fclose(chk); }
    }
    CHECK(aucun_cree, "fichier_non_cree_contrat_wl");

    /* Temoin : le chemin rendu reste ecrivable/relisible par l'appelant. */
    int temoin_utilisable = 1;
    if (noms[0][0]) {
        FILE* f = owl_fopen(noms[0], "wb");
        if (f == NULL) temoin_utilisable = 0;
        else {
            fputs("temoin", f);
            fclose(f);
            FILE* r = owl_fopen(noms[0], "rb");
            if (r == NULL) temoin_utilisable = 0;
            else {
                char buf[16] = {0};
                size_t n = fread(buf, 1, sizeof(buf) - 1, r);
                fclose(r);
                if (n == 0 || strcmp(buf, "temoin") != 0) temoin_utilisable = 0;
            }
            owl_remove(noms[0]);
        }
    } else {
        temoin_utilisable = 0;
    }
    CHECK(temoin_utilisable, "chemin_utilisable_par_appelant");

    printf("   temp file securise : %d/%d\n", g_pass, g_pass + g_fail);
    return g_fail;
}
