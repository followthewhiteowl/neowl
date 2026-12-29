// SPDX-License-Identifier: AGPL-3.0-only
/* http_multipart_temp_test.c — temp d'upload securise (, CWE-377).
 *
 * owl_multipart_write_temp (http_multipart.c) depose le CONTENU d'un fichier
 * d'upload (donnees d'un client potentiellement hostile) dans un fichier
 * temporaire avant de le lier a l'instance FichierTeleverse. Le chemin etait
 * construit de maniere PREVISIBLE :
 *
 *   owl_upload_<pid>_<seq>_<adresse source hex>.tmp
 *
 * puis ouvert via owl_fopen "wb" SANS O_EXCL ni O_NOFOLLOW. Sur un /tmp
 * partage (POSIX), un utilisateur local qui devine ce chemin (pid connu de
 * tout le monde, seq = compteur process demarrant a 1) peut y pre-planter un
 * symlink et detourner l'ecriture des donnees d'upload vers un fichier
 * victime (CWE-377). C'est le site le plus expose du sweep : la donnee ecrite
 * vient directement de l'attaquant.
 *
 * Le fix cable owl_multipart_write_temp sur le helper owl_fichier_temp_cree
 * (nom CSPRNG 128 bits imprevisible + creation atomique exclusive). Ce
 * self-test verrouille la mitigation cote site d'upload :
 *   - imprevisibilite : N chemins successifs tous distincts, aucun ne contient
 *     le pid nu du process (le defaut historique etait devinable depuis le
 *     seul pid) ;
 *   - round-trip : le contenu ecrit est relu intact (l'upload passe toujours
 *     de bout en bout apres migration) ;
 *   - non-ecrasement : un marqueur distinct par fichier, tous relus intacts
 *     (deux uploads concurrents ne se marchent pas dessus) ;
 *   - pas de fuite : owl_multipart_remove_temp efface bien le temp.
 *
 * HORS SCOPE ici (documente, pas une tautologie) : le refus d'un symlink
 * pre-plante exactement au chemin cible (O_NOFOLLOW). Le nom etant desormais
 * imprevisible par construction, on ne peut pas planter le lien AVANT l'appel
 * sans connaitre le nom — ce qui annulerait la garantie testee. Couvert au
 * niveau du helper lui-meme (owl_temp_file_test.c, meme raisonnement).
 *
 * Execute via `owl --self-test-multipart-temp` (cf. main.c). C pur, pas de
 * vm_init : owl_multipart_write_temp ne touche pas la VM. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#ifdef _WIN32
  #include <process.h>
  #define owl_mpt_pid() ((long)_getpid())
#else
  #include <unistd.h>
  #define owl_mpt_pid() ((long)getpid())
#endif

#include "../http_multipart.h"

static int g_pass = 0;
static int g_fail = 0;

static void compte(int ok, const char* label, int ligne) {
    if (ok) g_pass++;
    else { g_fail++; fprintf(stderr, "  FAIL [%s] (ligne %d)\n", label, ligne); }
}
#define CHECK(expr, label) compte((expr) ? 1 : 0, (label), __LINE__)

#define OWL_MPT_N 8

int http_multipart_temp_self_test_run(void) {
    printf("== Temp upload securise : nom imprevisible + round-trip (fix/2889) ==\n");

    char paths[OWL_MPT_N][1024];
    char payloads[OWL_MPT_N][64];
    for (int i = 0; i < OWL_MPT_N; i++) {
        paths[i][0] = '\0';
        snprintf(payloads[i], sizeof(payloads[i]), "upload_data_%d_marqueur", i);
    }

    for (int i = 0; i < OWL_MPT_N; i++) {
        int rc = owl_multipart_write_temp(payloads[i], strlen(payloads[i]),
                                          paths[i], sizeof(paths[i]));
        CHECK(rc == 0, "write_temp_reussi");
        if (rc != 0) paths[i][0] = '\0';
    }

    /* --- Imprevisibilite : N chemins tous distincts. --- */
    int tous_distincts = 1;
    for (int i = 0; i < OWL_MPT_N && tous_distincts; i++) {
        if (!paths[i][0]) continue;
        for (int j = i + 1; j < OWL_MPT_N; j++) {
            if (!paths[j][0]) continue;
            if (strcmp(paths[i], paths[j]) == 0) { tous_distincts = 0; break; }
        }
    }
    CHECK(tous_distincts, "chemins_tous_distincts");

    /* Le nom ne doit pas se reduire au pid nu : exactement le defaut CWE-377
     * corrige ("owl_upload_<pid>_..." -> devinable en connaissant juste le
     * pid, visible de tout utilisateur local via /proc ou tasklist). */
    char pidStr[32];
    snprintf(pidStr, sizeof(pidStr), "%ld", owl_mpt_pid());
    int aucun_pid_nu = 1;
    for (int i = 0; i < OWL_MPT_N; i++) {
        if (paths[i][0] && strstr(paths[i], pidStr) != NULL) { aucun_pid_nu = 0; break; }
    }
    CHECK(aucun_pid_nu, "nom_ne_contient_pas_le_pid_nu");

    /* --- Round-trip + non-ecrasement : chaque payload relu doit etre
     * exactement celui ecrit (preuve que l'upload passe de bout en bout ET
     * qu'aucune creation n'a ecrase une precedente). --- */
    int round_trip_ok = 1;
    for (int i = 0; i < OWL_MPT_N; i++) {
        if (!paths[i][0]) { round_trip_ok = 0; continue; }
        FILE* f = fopen(paths[i], "rb");  /* narrow-ok : chemin ASCII genere */
        if (!f) { round_trip_ok = 0; continue; }
        char buf[128] = {0};
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        if (n != strlen(payloads[i]) || strcmp(buf, payloads[i]) != 0) round_trip_ok = 0;
    }
    CHECK(round_trip_ok, "contenu_relu_intact_aucun_ecrasement");

    /* --- Cleanup : pas de fuite de fichiers temp. --- */
    for (int i = 0; i < OWL_MPT_N; i++) {
        if (paths[i][0]) owl_multipart_remove_temp(paths[i]);
    }
    int tous_effaces = 1;
    for (int i = 0; i < OWL_MPT_N; i++) {
        if (!paths[i][0]) continue;
        FILE* f = fopen(paths[i], "rb");  /* narrow-ok */
        if (f) { tous_effaces = 0; fclose(f); }
    }
    CHECK(tous_effaces, "remove_temp_ne_laisse_pas_de_fuite");

    printf("   temp upload securise : %d/%d\n", g_pass, g_pass + g_fail);
    return g_fail;
}
