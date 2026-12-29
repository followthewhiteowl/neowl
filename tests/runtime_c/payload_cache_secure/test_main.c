/*  — verrou du durcissement du repertoire de cache d'extraction
 * single-file (owl-build / mega).
 *
 * Le cache <TEMP>/owl-build-<size_hex> est a nom PREVISIBLE (cle = taille du
 * payload seule). Sur un /tmp POSIX partage (world-writable + sticky), un
 * attaquant local pouvait pre-creer ce dossier (ou un symlink) et y planter
 * une toolchain malveillante : owl-build l'adoptait et l'executait. La digue
 * vit dans secure_cache_dir (src/payload_extract.c), qui refuse d'adopter un
 * dossier qu'on ne vient pas de creer soi-meme en exclusivite OU qui n'est pas
 * un vrai dossier possede par l'uid courant et non accessible en ecriture par
 * group/other.
 *
 * Pourquoi un harnais C dedie et pas un scenario .owl : le mecanisme opere au
 * niveau du systeme de fichiers (mkdir exclusif, lstat, uid/mode), avant tout
 * runtime OWL ; aucune native n'y donne acces. On ne peut pas non plus prouver
 * le refus en fabriquant un vrai cache hostile dans une vraie campagne mega.
 * Le harnais fabrique des fixtures de systeme de fichiers SYNTHETIQUES (dossier
 * frais, symlink, fichier, dossier world-writable) et verifie la decision.
 *
 * Le corps de secure_cache_dir n'est PAS recopie ici : run.sh l'EXTRAIT tel
 * quel depuis src/payload_extract.c (bornage sur la signature exacte) et
 * l'appende a la suite de ce fichier avant compilation. On teste le code du
 * jour, pas une copie qui pourrait diverger.
 *
 * POSIX uniquement : le vecteur reel est /tmp partage. Sur Windows %TEMP% est
 * per-user (menace neutralisee) et simuler une appartenance etrangere y est
 * impraticable — run.sh saute proprement (SKIP, exit 0).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

/* Definition reelle appendee plus bas par run.sh (extraite du source). */
static int secure_cache_dir(const char* path);

static int fails = 0;

static void check_eq(const char* label, int got, int expected) {
    if (got != expected) {
        fprintf(stderr, "FAIL [%s]: secure_cache_dir=%d, attendu %d\n",
                label, got, expected);
        fails++;
    } else {
        printf("OK   [%s]: secure_cache_dir=%d\n", label, got);
    }
}

int main(void) {
    char tmpl[] = "/tmp/owlcachetestXXXXXX";
    char* base = mkdtemp(tmpl);
    if (!base) {
        fprintf(stderr, "payload_cache_secure: mkdtemp a echoue (%s)\n",
                strerror(errno));
        return 2;
    }

    char path[1024];

    /* 1. Chemin inexistant -> creation en exclusivite (retour 1). */
    snprintf(path, sizeof(path), "%s/fresh", base);
    check_eq("creation fraiche", secure_cache_dir(path), 1);
    {
        struct stat st;
        if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
            fprintf(stderr, "FAIL [creation fraiche]: dossier non cree\n");
            fails++;
        }
        if (st.st_mode & (S_IWGRP | S_IWOTH)) {
            fprintf(stderr, "FAIL [creation fraiche]: dossier cree accessible "
                            "en ecriture par group/other (mode %o)\n",
                    (unsigned)(st.st_mode & 07777));
            fails++;
        }
    }

    /* 2. Deuxieme appel sur le dossier qu'on vient de creer (nous le possedons,
     *    mode 0700) -> reutilisation acceptee (retour 0). */
    check_eq("reutilisation saine", secure_cache_dir(path), 0);

    /* 3. Symlink pre-plante au chemin de cache -> refus (retour -1).
     *    C'est le coeur du vecteur : le lien ne doit jamais etre suivi/adopte. */
    snprintf(path, sizeof(path), "%s/islink", base);
    if (symlink("/tmp", path) != 0) {
        fprintf(stderr, "payload_cache_secure: symlink a echoue (%s)\n",
                strerror(errno));
        return 2;
    }
    check_eq("symlink refuse", secure_cache_dir(path), -1);

    /* 4. Fichier regulier au chemin de cache -> refus (retour -1). */
    snprintf(path, sizeof(path), "%s/isfile", base);
    {
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) {
            fprintf(stderr, "payload_cache_secure: open fixture a echoue (%s)\n",
                    strerror(errno));
            return 2;
        }
        close(fd);
    }
    check_eq("fichier refuse", secure_cache_dir(path), -1);

    /* 5. Dossier pre-existant accessible en ecriture par group+other (0777) :
     *    exactement ce qu'un attaquant planterait pour y glisser une toolchain.
     *    Refus (retour -1) meme s'il est de type dossier et possede par nous. */
    snprintf(path, sizeof(path), "%s/worldwritable", base);
    if (mkdir(path, 0777) != 0) {
        fprintf(stderr, "payload_cache_secure: mkdir fixture a echoue (%s)\n",
                strerror(errno));
        return 2;
    }
    /* mkdir applique l'umask ; force les bits d'ecriture group/other. */
    if (chmod(path, 0777) != 0) {
        fprintf(stderr, "payload_cache_secure: chmod fixture a echoue (%s)\n",
                strerror(errno));
        return 2;
    }
    check_eq("world-writable refuse", secure_cache_dir(path), -1);

    if (fails > 0) {
        printf("RESULT: RED (%d ecart(s)) — le durcissement du cache "
               "d'extraction ne refuse pas les dossiers hostiles comme attendu\n",
               fails);
        return 1;
    }
    printf("RESULT: GREEN (secure_cache_dir cree en exclusivite, reutilise un "
           "cache sain, et refuse symlink / fichier / dossier world-writable)\n");
    return 0;
}
