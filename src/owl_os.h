// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef OWL_OS_H
#define OWL_OS_H

/*
 * owl_os — couche-frontière OS unique ( « sandwich UTF-8 » + ).
 *
 * OWL manipule tous ses chemins et toutes ses chaînes en UTF-8. Les API système
 * Windows existent en deux variantes : narrow (…A, interprétées via la code page
 * ANSI du poste) et large (…W, UTF-16). Passer un chemin UTF-8 à une API narrow
 * le fait relire en CP-1252 : un dossier accentué devient introuvable, une valeur
 * de registre accentuée ressort corrompue (ses octets UTF-8 relus en CP-1252).
 * Le défaut est SILENCIEUX (invisible sur un chemin ASCII) — d'où sa récidive.
 *
 * Ce module est l'UNIQUE frontière : sous Windows, conversion UTF-8 <-> UTF-16 au
 * dernier moment vers les API larges ; sous POSIX, pass-through (narrow déjà
 * UTF-8). Aucun module de production ne doit appeler fopen / opendir / Reg…A /
 * GetModuleFileNameA / _fullpath / getenv brut : la garde scripts/lint_narrow_io.sh
 * échoue la batterie si un appel narrow réapparaît dans un fichier déjà migré.
 */

#include <stdio.h>
#include <stddef.h>
#include <stdbool.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Séparateur de chemin natif (canonique) + variante tolérée. */
#if defined(_WIN32)
  #define OWL_PATH_SEP_CHAR '\\'
  #define OWL_PATH_SEP_ALT  '/'
#else
  #define OWL_PATH_SEP_CHAR '/'
  #define OWL_PATH_SEP_ALT  '\\'
#endif

/* ── Fichiers ─────────────────────────────────────────────────────────────── */
FILE* owl_fopen(const char* path, const char* mode);
FILE* owl_fsopen(const char* path, const char* mode, int shflag);
int   owl_remove(const char* path);
int   owl_rename(const char* a, const char* b);
int   owl_stat(const char* path, struct stat* out);
int   owl_mkdir_one(const char* path);
int   owl_rmdir(const char* path);
int   owl_chdir(const char* path);
char* owl_getcwd(char* buf, size_t sz);
const char* owl_getenv(const char* name);

/* ── Dossiers (type opaque, énumération UTF-8) ────────────────────────────── */
typedef struct OwlDir OwlDir;
OwlDir*     owl_opendir(const char* path);
const char* owl_readdir(OwlDir* d);
void        owl_closedir(OwlDir* d);

/* Chemin absolu de l'exécutable en cours, en UTF-8. Remplit `buf`, renvoie la
 * longueur (>0) en cas de succès, 0 sinon. */
int owl_module_path(char* buf, int size);

/* Variante ZÉRO HEAP de owl_module_path, pour les contextes où le tas est
 * interdit : crash-handler (le thread qui plante peut détenir le verrou du tas,
 * un malloc y deadlockerait) et pile presque épuisée ( : ~4,8 Ko
 * restants quand le dump démarre). Sous Windows, GetModuleFileNameW écrit dans
 * un buffer WCHAR de PILE de taille MAX_PATH (~520 o) puis WideCharToMultiByte
 * convertit vers `out` fourni par l'appelant — aucune allocation, empreinte pile
 * minimale. Même contrat de retour que owl_module_path (longueur >0, 0 sinon). */
int owl_module_path_stack(char* out, int cap);

/* Résout `in` en chemin absolu UTF-8 dans `out`. Renvoie 0 si succès, -1 sinon.
 * Hors Windows : identité (les callers actuels gardent ce chemin sous _WIN32). */
int owl_fullpath(char* out, const char* in, size_t outSize);

/* Ouvre une ressource (URL, fichier) via le shell système (Windows :
 * ShellExecuteW). Renvoie Vrai si le lancement a réussi. Hors Windows : Faux
 * (le caller gère via fork/exec). */
bool owl_shellexecute(const char* verb, const char* file, const char* params);

/* Crée un fichier temporaire sécurisé : TEMPDIR/<prefixe>_<aléatoire>.<ext>
 * (TEMPDIR = %TEMP%/%TMP% sinon /tmp). Le suffixe vient d'un CSPRNG OS (128
 * bits) : imprévisible, PAS un dérivé devinable (pid, pointeur, compteur). La
 * création est ATOMIQUE EXCLUSIVE — POSIX open(O_CREAT|O_EXCL|O_NOFOLLOW, 0600),
 * Windows CreateFileW(CREATE_NEW) : échoue si la cible existe déjà et, sous
 * POSIX, refuse de suivre un symlink pré-planté. Nom imprévisible + réservation
 * atomique = course symlink TOCTOU cassée sur /tmp partagé (CWE-377).
 *
 * Le fichier est créé VIDE puis le descripteur interne fermé avant le retour :
 * le caller réécrit PAR CHEMIN (reopen). C'est l'imprévisibilité du nom qui
 * protège ce reopen, pas un fd conservé. Écrit le chemin dans out_chemin
 * (respecte cap). Renvoie true en cas de succès, false sinon (cap trop petit,
 * épuisement des tentatives, erreur I/O). */
bool owl_fichier_temp_cree(const char* prefixe, const char* ext,
                           char* out_chemin, size_t cap);

/* Variante NOM-SEUL : génère <dir>/<prefixe>_<aléatoire>.<ext> mais NE CRÉE
 * PAS le fichier. Même source d'entropie que owl_fichier_temp_cree (CSPRNG OS,
 * 128 bits) : nom imprévisible, pas un dérivé devinable (pid, time, compteur).
 * `dir` NULL/vide -> répertoire temp résolu (%TEMP%/%TMP%/$TMPDIR sinon /tmp) ;
 * sinon le dossier fourni (séparateur final retiré). Destiné aux contrats qui
 * exigent un chemin sans création (fFichierTemp) : l'imprévisibilité du nom
 * casse la course symlink TOCTOU sur temp partagé (CWE-377) alors même que le
 * fichier n'est pas réservé d'avance. Écrit le chemin dans out_chemin (respecte
 * cap). Renvoie true en cas de succès, false sinon (cap trop petit, échec
 * CSPRNG). */
bool owl_fichier_temp_nom(const char* dir, const char* prefixe, const char* ext,
                          char* out_chemin, size_t cap);

#if defined(_WIN32)
  #ifndef FILE_ATTRIBUTE_HIDDEN
    #define FILE_ATTRIBUTE_HIDDEN 0x00000002
  #endif
  #ifndef INVALID_FILE_ATTRIBUTES
    #define INVALID_FILE_ATTRIBUTES ((unsigned long)-1)
  #endif
  /* Attributs de fichier (GetFileAttributesW). INVALID_FILE_ATTRIBUTES en échec. */
  unsigned long owl_file_attributes(const char* path);

  /* Convertisseurs UTF-8 <-> UTF-16 UNIQUES du projet (frontière des API …W).
   * Résultat alloué sur le tas : le caller libère (free). NULL en cas d'échec. */
  wchar_t* owl_utf8_to_wide(const char* s);
  char*    owl_wide_to_utf8(const wchar_t* w);
#endif

#ifdef __cplusplus
}
#endif

#endif /* OWL_OS_H */
