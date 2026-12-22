// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef owl_process_h
#define owl_process_h

/* owl_process — lancement synchrone d'un processus externe, cross-platform.
 *
 * API volontairement isolee du reste du moteur : ce fichier n'inclut AUCUN
 * header interne OWL (object.h, vm.h, scanner.h...). Il peut donc inclure
 * <windows.h> sans collisionner avec le TokenType du scanner (meme precaution
 * que owl_parallel.c). La glue VM/registry (fn_execute_commande) vit dans
 * stdlib_runtime.c et ne parle a l'OS qu'au travers de cette API.
 *
 * Semantique :
 *   - argv passe tel quel au process (aucun shell, aucun re-decoupage) ;
 *   - stdout/stderr dirige selon un mode par flux (capture / console / ignore,
 *     + fusion pour stderr) ;
 *   - entree standard ecrite puis fermee ;
 *   - environnement en OVERLAY sur l'env herite (les cles fournies ajoutent /
 *     ecrasent, le reste de l'env parent subsiste) ;
 *   - timeout en ms (0 = illimite) : au dela, le process est tue. */

#include <stddef.h>

/* Destination d'un flux. Alignee 1:1 avec les sentinels OWL_CMD_* (sentinels.h)
 * mais redeclaree ici pour garder le header autonome. L'appelant convertit. */
typedef enum {
    OWL_PROC_STREAM_CAPTURE = 0,  /* garde le flux dans un buffer */
    OWL_PROC_STREAM_CONSOLE = 1,  /* herite le fd du parent */
    OWL_PROC_STREAM_IGNORE  = 2,  /* jette (NUL / /dev/null) */
    OWL_PROC_STREAM_MERGE   = 3,  /* stderr uniquement : verse dans stdout */
} OwlProcStreamMode;

typedef struct {
    const char*        program;       /* chemin/nom de l'executable */
    const char* const* argv;          /* argv[0..argc-1], SANS le program en tete */
    int                argc;
    const char*        cwd;           /* dossier de travail, NULL = herite */
    OwlProcStreamMode  stdoutMode;
    OwlProcStreamMode  stderrMode;    /* MERGE legal ici seulement */
    long               timeoutMs;     /* 0 = illimite */
    const char*        stdinData;     /* NULL ou "" = rien a ecrire */
    size_t             stdinLen;
    /* Overlay d'environnement : envKeys[i]=envVals[i], envCount entrees. */
    const char* const* envKeys;
    const char* const* envVals;
    int                envCount;
    /* Mode detache (fire-and-forget) : 1 = lance l'enfant detache du host,
     * N'ATTEND PAS et rend la main aussitot. stdio -> /dev/null (NUL), les
     * modes de flux / l'entree standard / le timeout sont ignores. Le PID
     * rendu est celui du vrai process long-vecu (petit-fils cote POSIX). */
    int                detached;
} OwlProcSpec;

typedef struct {
    int    launched;     /* 1 si le process a demarre, 0 si lancement impossible */
    int    exitCode;     /* code de sortie (indefini si !launched) */
    int    timedOut;     /* 1 si tue pour depassement de timeout */
    long   pid;          /* PID du process (0 si !launched) */
    char*  out;          /* stdout capture (malloc, peut etre NULL), a liberer */
    size_t outLen;
    char*  err;          /* stderr capture (malloc, peut etre NULL), a liberer */
    size_t errLen;
} OwlProcResult;

/* Lance le process, attend sa fin (ou son timeout), remplit res. Retourne 0 si
 * le process a pu etre lance (meme s'il renvoie un code non nul ou expire), -1
 * si le lancement lui-meme a echoue (programme introuvable, fork/pipe KO). Les
 * buffers res->out / res->err sont alloues par malloc et doivent etre liberes
 * via owl_process_result_free.
 *
 * Si spec->detached : lance l'enfant detache puis rend la main sans attendre.
 * res->launched / res->pid sont renseignes, res->exitCode = 0, res->timedOut = 0,
 * out/err restent NULL. Retour 0 si le spawn a abouti, -1 sinon. */
int  owl_process_run(const OwlProcSpec* spec, OwlProcResult* res);
void owl_process_result_free(OwlProcResult* res);

#endif /* owl_process_h */
