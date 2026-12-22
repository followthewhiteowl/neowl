// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#include "owl_stdlib.h"
#include "owl_registry.h"
#include "owl_os.h"
#include "vm.h"
#include "memory.h"
#include "owl_errors.h"
#include "mime_types.h"
#include "compiler.h"  /*  — ressources projet declarees (compiler_projet_ressources_*) */
#include "resource_runtime.h"  /*  LOT 2 — ressources embarquees dans l'exe owl-build */

#include <sys/stat.h>
#include <sys/types.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <ctype.h>

/* La couche-frontière OS (wrappers UTF-8 <-> Win32 larges) vit dans owl_os.
 * Ce fichier n'inclut que les en-têtes des symboles plateforme encore utilisés
 * DANS son propre corps (partage _SH_DENY* sous Windows, flock sous POSIX). */
#ifdef _WIN32
  #include <direct.h>
  #include <io.h>
  #include <share.h>      /* _SH_DENY* */
  #define PATH_SEP_CHAR        '\\'
  #define PATH_SEP_ALT         '/'
#else
  #include <unistd.h>
  #include <sys/file.h>   /* flock */
  #define PATH_SEP_CHAR        '/'
  #define PATH_SEP_ALT         '\\'
#endif

/* Détecte si une entrée de répertoire est "cachée" au sens OWL :
 *  - convention POSIX : nom commençant par '.'
 *  - Windows : OR attribut FILE_ATTRIBUTE_HIDDEN
 * Convention unifiée pour que '.foo' soit caché quel que soit l'OS. */
static bool entry_is_hidden(const char* baseName, const char* fullPath) {
    if (baseName != NULL && baseName[0] == '.') return true;
#ifdef _WIN32
    unsigned long attrs = owl_file_attributes(fullPath);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_HIDDEN)) {
        return true;
    }
#else
    (void)fullPath;
#endif
    return false;
}

/* Emit a structured native error for a failed I/O operation.
 * `op` is the native name (used as {native} slot), `path` may be NULL. */
static void file_error(const char* op, const char* path) {
    owl_emit_native_error(E_NATIVE_IO_FAILURE, op,
                          "native", op,
                          "path", path != NULL ? path : "?",
                          "detail", strerror(errno),
                          NULL);
}

/* ================================================================
 * FILE I/O
 * Handles are 1-based (OWL convention). 0 = invalid.
 * ================================================================ */

#define MAX_OPEN_FILES 32
static FILE* openFiles[MAX_OPEN_FILES];
static bool fileSlotUsed[MAX_OPEN_FILES];
static char openFilePaths[MAX_OPEN_FILES][260]; /* path memorisé pour .NomFichier */
static bool fileSlotDeleteOnClose[MAX_OPEN_FILES]; /* foSuppressionAutomatique */

/* Extract file handle (1-based) from a Value.
 * Accepts: integer/real handle, or FichierDisque ObjInstance (lit _handle).
 * Returns 0 if invalid. */
static int extract_file_handle(Value v) {
    if (IS_INTEGER(v)) return (int)AS_INTEGER(v);
    if (IS_REAL(v)) return (int)AS_REAL(v);
    if (IS_INSTANCE(v)) {
        ObjInstance* inst = AS_INSTANCE(v);
        if (inst->structName != NULL
            && strcmp(inst->structName->chars, "FichierDisque") == 0) {
            Value h;
            /*  lot 6 : root inst pendant obj_copy_string ; inst n'est
             * sur la VM stack qu'au moment de l'appel mais on est dans un
             * helper C, defensive push. */
            vm_push(v);
            ObjString* key = obj_copy_string("_handle", 7);
            vm_pop();
            if (table_get(&inst->fields, key, &h)) {
                if (IS_INTEGER(h)) return (int)AS_INTEGER(h);
            }
        }
    }
    return 0;
}

/* fOuvre mode constants — defined early so fopen_internal can use them */
/* fo* mode constants : centralisees dans sentinels.h, bit-flags combinables */
#define FO_LECTURE                OWL_FO_LECTURE
#define FO_ECRITURE               OWL_FO_ECRITURE
#define FO_LECTURE_ECRITURE       OWL_FO_LECTURE_ECRITURE
#define FO_AJOUT                  OWL_FO_AJOUT
#define FO_ACCESS_MASK            OWL_FO_ACCESS_MASK

#define FO_CREATION               OWL_FO_CREATION
#define FO_CREATION_SI_INEXISTANT OWL_FO_CREATION_SI_INEXISTANT
#define FO_CREATION_MASK          OWL_FO_CREATION_MASK

#define FO_BLOQUE_LECTURE         OWL_FO_BLOQUE_LECTURE
#define FO_BLOQUE_ECRITURE        OWL_FO_BLOQUE_ECRITURE
#define FO_SUPPRESSION_AUTO       OWL_FO_SUPPRESSION_AUTO
#define FO_ACCES_SEQUENTIEL       OWL_FO_ACCES_SEQUENTIEL

/* Sentinelles des familles fo, fr, fd centralisees dans sentinels.h */
#include "sentinels.h"

static int alloc_file_slot(void) {
    for (int i = 0; i < MAX_OPEN_FILES; i++) {
        if (!fileSlotUsed[i]) return i;
    }
    return -1;
}

/* Ouverture bas-niveau partagée : retourne un slot 1-based (ou -1).
 * Le mode est une combinaison bitwise de constantes fo* (canon 3036036).
 * On décompose en familles : accès, création, encodage, blocage, divers.
 * Encodage et blocage sont acceptés syntaxiquement mais no-op en OWL
 * (UTF-8 unifié, pas de file locking inter-process).
 * fn_fopen (forme `f = fOuvre(...)`) et fn_fopen_method (forme `.Ouvre`)
 * s'appuient toutes deux dessus. */
static int fopen_internal(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return -1;
    const char* path = AS_CSTRING(args[0]);

    int mode = 0;
    if (argCount >= 2) {
        if (IS_INTEGER(args[1])) mode = (int)AS_INTEGER(args[1]);
        else if (IS_REAL(args[1])) mode = (int)AS_REAL(args[1]);
    }

    /* Famille accès : si rien n'est précisé, défaut canon = foLectureEcriture. */
    int access = mode & FO_ACCESS_MASK;
    if (access == 0) access = FO_LECTURE_ECRITURE;

    /* Famille création : 0 = ouvrir existant ; FO_CREATION = créer/écraser ;
     * FO_CREATION_SI_INEXISTANT = ne créer que si absent. */
    int creation = mode & FO_CREATION_MASK;

    /* Pour foCreationSiInexistant, vérifier l'absence avant de tenter
     * la création (sinon erreur canon). */
    if (creation == FO_CREATION_SI_INEXISTANT) {
        FILE* check = owl_fopen(path, "rb");
        if (check != NULL) {
            fclose(check);
            file_error("fOuvre", path);
            return -1;
        }
    }

    /* Mapping (access, creation) → mode fopen() C. */
    const char* modeStr;
    if (access == FO_AJOUT) {
        /* "ab" crée le fichier si absent par défaut. */
        modeStr = "ab";
    } else if (creation == FO_CREATION || creation == FO_CREATION_SI_INEXISTANT) {
        /* Création/écrasement : "wb" seul (écriture seule) ou "w+b" (R+W). */
        if (access == FO_LECTURE_ECRITURE || access == FO_LECTURE) {
            modeStr = "w+b";
        } else {
            modeStr = "wb";  /* foEcriture pure */
        }
    } else {
        /* Ouvrir un fichier existant. */
        if (access == FO_LECTURE)        modeStr = "rb";
        else                              modeStr = "r+b"; /* écriture/lecture+écriture */
    }

    int slot = alloc_file_slot();
    if (slot < 0) {
        owl_emit_native_error(E_NATIVE_IO_TOO_MANY_OPEN, "fOuvre",
                              "native", "fOuvre",
                              NULL);
        return -1;
    }

    /* foBloqueEcriture / foBloqueLecture : verrou de partage exclusif.
     *  - foBloqueEcriture : refuse aux autres process d'OUVRIR en écriture
     *    (lecture concurrente tolérée).
     *  - foBloqueLecture  : refuse aux autres process de LIRE le fichier.
     *  Combinables (deny read+write).
     * Implémenté par :
     *  - Windows : _fsopen avec le flag de partage _SH_DENY* adéquat →
     *    l'OS refuse toute ouverture concurrente interdite jusqu'à fclose
     *    (verrou natif, distingue read/write).
     *  - POSIX : fopen + flock(LOCK_EX | LOCK_NB) advisory. flock ne
     *    distingue pas deny-read de deny-write : un verrou exclusif est
     *    posé dès qu'un des deux flags est demandé (best-effort, visible
     *    seulement des autres process qui font flock aussi). */
    bool blockWrite = (mode & FO_BLOQUE_ECRITURE) != 0;
    bool blockRead  = (mode & FO_BLOQUE_LECTURE) != 0;
    FILE* f;
#ifdef _WIN32
    if (blockRead && blockWrite) {
        f = owl_fsopen(path, modeStr, _SH_DENYRW);
    } else if (blockRead) {
        f = owl_fsopen(path, modeStr, _SH_DENYRD);
    } else if (blockWrite) {
        f = owl_fsopen(path, modeStr, _SH_DENYWR);
    } else {
        f = owl_fopen(path, modeStr);
    }
#else
    f = owl_fopen(path, modeStr);
#endif
    if (f == NULL) { file_error("fOuvre", path); return -1; }

#ifndef _WIN32
    if (blockWrite || blockRead) {
        if (flock(fileno(f), LOCK_EX | LOCK_NB) != 0) {
            fclose(f);
            file_error("fOuvre", path);
            return -1;
        }
    }
#endif

    openFiles[slot] = f;
    fileSlotUsed[slot] = true;
    fileSlotDeleteOnClose[slot] = (mode & FO_SUPPRESSION_AUTO) != 0;
    /* Memorize path for .NomFichier method on FichierDisque */
    size_t plen = strlen(path);
    if (plen < sizeof(openFilePaths[slot])) {
        memcpy(openFilePaths[slot], path, plen + 1);
    } else {
        openFilePaths[slot][0] = '\0';
    }
    owl_clear_error();
    return slot + 1; /* 1-based */
}

/* Méthode .Ouvre(chemin[, mode]) / .Open — ouverture fluente sur une
 * instance FichierDisque. Délègue l'ouverture réelle à fopen_internal (même
 * sémantique de modes fo*), puis range le handle obtenu dans l'objet
 * (_handle + Handle + NomFichier). Retourne l'instance (chaînable). */
static Value fn_fopen_method(int argCount, Value* args) {
    if (argCount < 2 || !IS_INSTANCE(args[0])) return NIL_VAL;
    ObjInstance* inst = AS_INSTANCE(args[0]);

    Value openArgs[2];
    int openArgc = 1;
    openArgs[0] = args[1];               /* chemin */
    if (argCount >= 3) { openArgs[1] = args[2]; openArgc = 2; }  /* mode */
    int handle = fopen_internal(openArgc, openArgs);

    /* inst_field_set_* allouent (clé + valeur) -> peuvent grow/GC : root
     * l'instance le temps du stockage. */
    vm_push(args[0]);
    inst_field_set_int(inst, "_handle", handle > 0 ? handle : 0);
    inst_field_set_int(inst, "Handle", handle > 0 ? handle : -1);
    if (handle > 0 && handle <= MAX_OPEN_FILES) {
        inst_field_set_str(inst, "NomFichier", openFilePaths[handle - 1]);
    }
    vm_pop();
    return args[0];
}

/* fFerme(handle) / fClose — doc 3036027.
 * Retour: 0 si fermé avec succès, -1 sur erreur. */
static Value fn_fclose(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) {
        owl_emit_native_error(E_NATIVE_IO_INVALID_HANDLE, "fFerme",
                              "native", "fFerme",
                              NULL);
        return INTEGER_VAL(-1);
    }
    int rc = fclose(openFiles[slot]);
    /* Snapshot avant reset pour foSuppressionAutomatique. */
    bool autoDelete = fileSlotDeleteOnClose[slot];
    char pathToDelete[260];
    if (autoDelete) {
        memcpy(pathToDelete, openFilePaths[slot], sizeof(pathToDelete));
    }
    openFiles[slot] = NULL;
    fileSlotUsed[slot] = false;
    fileSlotDeleteOnClose[slot] = false;
    openFilePaths[slot][0] = '\0';
    if (rc != 0) { file_error("fFerme", "erreur de fermeture"); return INTEGER_VAL(-1); }
    if (autoDelete && pathToDelete[0] != '\0') {
        /* foSuppressionAutomatique : retire le fichier après fermeture
         * (remove() = portable Windows + POSIX). Échec silencieux : la
         * sémantique canon est "best-effort delete on close". */
        owl_remove(pathToDelete);
    }
    owl_clear_error();
    return INTEGER_VAL(0);
}

/* Parser de coerce vers FichierDisque — enregistre via le registry.
 * - Integer handle (from fOuvre): wraps into ObjInstance "FichierDisque"
 * - Already a FichierDisque: pass-through
 * - Invalid (handle <= 0, fOuvre failed): returns NIL_VAL
 *
 * Le compilo emet __InstanceCoerce(v, "FichierDisque") qui dispatch ici. */
static Value parse_to_fichierdisque(Value v) {
    /* Pass-through if already FichierDisque */
    if (IS_INSTANCE(v)) {
        ObjInstance* inst = AS_INSTANCE(v);
        if (inst->structName != NULL
            && strcmp(inst->structName->chars, "FichierDisque") == 0) {
            return v;
        }
    }
    int handle = 0;
    if (IS_INTEGER(v)) handle = (int)AS_INTEGER(v);
    else if (IS_REAL(v)) handle = (int)AS_REAL(v);
    else return NIL_VAL;
    if (handle <= 0 || handle > MAX_OPEN_FILES) return NIL_VAL;
    int slot = handle - 1;
    if (!fileSlotUsed[slot]) return NIL_VAL;

    /*  lot 6 : root name pendant obj_new_instance ; populate via
     * helpers canon inst_field_set_* qui rootent inst/key/val. */
    ObjString* name = obj_copy_string("FichierDisque", 13);
    vm_push(OBJ_VAL(name));
    ObjInstance* inst = obj_new_instance(name);
    vm_pop();
    inst_field_set_int(inst, "_handle", handle);
    inst_field_set_int(inst, "Handle", handle);
    inst_field_set_str(inst, "NomFichier", openFilePaths[slot]);
    return OBJ_VAL(inst);
}

/* fOuvre(chemin[, mode]) / fOpen — ouvre un fichier et retourne un
 * FichierDisque (ou NIL si l'ouverture échoue). L'ouverture réelle est
 * déléguée à fopen_internal (slot bas-niveau) puis wrappée en instance. */
static Value fn_fopen(int argCount, Value* args) {
    int handle = fopen_internal(argCount, args);
    if (handle < 0) return NIL_VAL;
    return parse_to_fichierdisque(INTEGER_VAL(handle));
}

/* fTaille(FichierDisque) / method .Taille() — size of currently open file.
 * Différent de fTaille(chaîne) qui stat(path). Ici on opère sur le handle. */
static Value fn_ftaille_open(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) return INTEGER_VAL(-1);
    FILE* f = openFiles[slot];
    long cur = ftell(f);
    fseek(f, 0, SEEK_END);
    long end = ftell(f);
    fseek(f, cur, SEEK_SET);
    return INTEGER_VAL((int64_t)end);
}

/* fNomFichier(FichierDisque) / method .NomFichier() — path of the open file. */
static Value fn_fnom_fichier(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) {
        return OBJ_VAL(obj_copy_string("", 0));
    }
    return OBJ_VAL(obj_copy_string(openFilePaths[slot],
                                   (int)strlen(openFilePaths[slot])));
}

/* fEcrit(handle, text|buffer [, taille]) / fWrite — doc 3036014.
 * Retour: nombre d'octets écrits (entier), -1 sur erreur. */
static Value fn_fwrite(int argCount, Value* args) {
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) return INTEGER_VAL(-1);
    const char* data = NULL; int len = 0;
    if (IS_STRING(args[1])) {
        data = AS_CSTRING(args[1]); len = AS_STRING(args[1])->length;
    } else if (IS_BUFFER(args[1])) {
        ObjBuffer* b = AS_BUFFER(args[1]); data = (const char*)b->bytes; len = b->length;
    } else {
        return INTEGER_VAL(-1);
    }
    if (argCount >= 3 && IS_INTEGER(args[2])) {
        int64_t maxLen = AS_INTEGER(args[2]);
        if (maxLen >= 0 && maxLen < len) len = (int)maxLen;
    }
    size_t n = fwrite(data, 1, (size_t)len, openFiles[slot]);
    if (n != (size_t)len) { file_error("fEcrit", "écriture partielle"); return INTEGER_VAL(-1); }
    return INTEGER_VAL((int64_t)n);
}

/* fEcritLigne(handle, text) / fWriteLine — doc 3036025.
 * Retour: Booléen (Vrai si succès, Faux sinon). */
static Value fn_fwriteline(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) return BOOL_VAL(false);
    if (!IS_STRING(args[1])) return BOOL_VAL(false);
    const char* text = AS_CSTRING(args[1]);
    int len = AS_STRING(args[1])->length;
    size_t n = fwrite(text, 1, (size_t)len, openFiles[slot]);
    if (n != (size_t)len) return BOOL_VAL(false);
    if (fputc('\n', openFiles[slot]) == EOF) return BOOL_VAL(false);
    return BOOL_VAL(true);
}

/* fLitLigne(handle) / fReadLine(handle) -> string */
static Value fn_freadline(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) {
        return OBJ_VAL(obj_copy_string("", 0));
    }

    char buf[4096];
    if (fgets(buf, (int)sizeof(buf), openFiles[slot]) == NULL) {
        return OBJ_VAL(obj_copy_string("", 0));
    }
    /* Strip trailing newline */
    int len = (int)strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
        len--;
    }
    return OBJ_VAL(obj_copy_string(buf, len));
}

/* fLitTout(handle) / fReadAll(handle) -> string */
static Value fn_freadall(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) {
        return OBJ_VAL(obj_copy_string("", 0));
    }

    FILE* f = openFiles[slot];
    long startPos = ftell(f);
    fseek(f, 0, SEEK_END);
    long endPos = ftell(f);
    fseek(f, startPos, SEEK_SET);

    long size = endPos - startPos;
    if (size <= 0) return OBJ_VAL(obj_copy_string("", 0));
    /* Guard against files too large for our int-based string length */
    if (size > INT_MAX - 1) {
        return OBJ_VAL(obj_copy_string("", 0));
    }

    char* buf = ALLOCATE(char, (int)size + 1);
    size_t readBytes = fread(buf, 1, (size_t)size, f);
    buf[readBytes] = '\0';
    ObjString* str = obj_copy_string(buf, (int)readBytes);
    FREE_ARRAY(char, buf, (int)size + 1);
    return OBJ_VAL(str);
}

/* ..Taille / ..Size (lecture seule) — octets du fichier ouvert. Getter
 * computé branché via FIELDS_FichierDisque. Réutilise fn_ftaille_open. */
Value owl_fichierdisque_taille_prop(int argCount, Value* args) {
    return fn_ftaille_open(argCount, args);
}

/* ..Position / ..Position (r) — position de lecture/écriture courante (octets
 * depuis le début). Le set passe par le hook onFieldSet (seek réel). */
Value owl_fichierdisque_position_prop(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot])
        return INTEGER_VAL(-1);
    return INTEGER_VAL((int64_t)ftell(openFiles[slot]));
}

/* ..FinDeFichier / ..EndOfFile (lecture seule) — LOOK-AHEAD strict : Vrai si
 * la PROCHAINE lecture serait en fin de fichier. On lit un octet et on le
 * remet (ungetc) — contrairement à feof() (fFinFichier) qui n'est vrai
 * qu'APRÈS une lecture ayant buté sur la fin (off-by-one dans une boucle). */
Value owl_fichierdisque_eof_prop(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot])
        return BOOL_VAL(true);
    FILE* f = openFiles[slot];
    int c = fgetc(f);
    if (c == EOF) return BOOL_VAL(true);
    ungetc(c, f);
    return BOOL_VAL(false);
}

/* Hook onFieldSet du type FichierDisque. ..Position est r/w : le storage vient
 * d'être posé, on applique le seek réel au FILE*. Le getter computé de
 * ..Position ignore ensuite le storage et relit ftell (position effective). */
void owl_fichierdisque_on_field_set(ObjInstance* inst, const char* fieldName) {
    if (strcasecmp(fieldName, "Position") != 0) return;
    int handle = extract_file_handle(OBJ_VAL(inst));
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) return;
    Value v;
    vm_push(OBJ_VAL(inst));
    ObjString* k = obj_copy_string(fieldName, (int)strlen(fieldName));
    vm_pop();
    int64_t pos = 0;
    if (table_get(&inst->fields, k, &v)) {
        if (IS_INTEGER(v)) pos = AS_INTEGER(v);
        else if (IS_REAL(v)) pos = (int64_t)AS_REAL(v);
    }
    fseek(openFiles[slot], (long)pos, SEEK_SET);
}

/* fPositionne(FichierDisque, position) / fSeek — déplacement ABSOLU du curseur,
 * compté en octets depuis le début du fichier. Forme fonction, miroir exact de
 * l'affectation de propriété `f..Position = position`. Pas d'argument d'origine :
 * la position est toujours absolue. Retour: Vrai si le déplacement a réussi,
 * Faux sinon (fichier non ouvert ou position invalide). */
static Value fn_fseek_abs(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) return BOOL_VAL(false);
    int64_t pos = 0;
    if (IS_INTEGER(args[1])) pos = AS_INTEGER(args[1]);
    else if (IS_REAL(args[1])) pos = (int64_t)AS_REAL(args[1]);
    else return BOOL_VAL(false);
    if (pos < 0) return BOOL_VAL(false);
    if (fseek(openFiles[slot], (long)pos, SEEK_SET) != 0) return BOOL_VAL(false);
    return BOOL_VAL(true);
}

/* fFinFichier(FichierDisque) / fEOF — look-ahead strict : Vrai si la PROCHAINE
 * lecture serait en fin de fichier. Forme fonction, miroir exact de la lecture
 * de propriété `f..FinDeFichier`. */
static Value fn_feof_lookahead(int argCount, Value* args) {
    return owl_fichierdisque_eof_prop(argCount, args);
}

/* fFichierExiste(path) / fFileExist(path) -> bool.
 * Teste un FICHIER regulier seul : Faux sur un repertoire (symetrique
 * de fn_dir_exists qui filtre S_IFDIR). Aligne sur le canon. */
static Value fn_ffichier_existe(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    const char* path = AS_CSTRING(args[0]);
    struct stat st;
    if (owl_stat(path, &st) != 0) return BOOL_VAL(false);
    return BOOL_VAL((st.st_mode & S_IFMT) == S_IFREG);
}

/* fSupprime(path) / fDelete(path) -> bool */
static Value fn_fdelete(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    const char* path = AS_CSTRING(args[0]);
    if (owl_remove(path) != 0) { file_error("fSupprime", path); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* Lit l'argument encodage optionnel des I/O texte ; défaut encUTF8
 * (passthrough octets, rétro-compatible). `idx` = position de l'arg
 * encodage (1 pour fChargeTexte, 2 pour fSauveTexte/fAjouteTexte). */
static int file_arg_encoding(int argCount, Value* args, int idx) {
    if (argCount > idx && IS_INTEGER(args[idx])) return (int)AS_INTEGER(args[idx]);
    return (int)OWL_ENC_UTF8;
}

/* fChargeTexte(path [, encodage]) / fLoadText -> string.
 * Décode les octets disque depuis `encodage` vers l'UTF-8 interne. Défaut
 * encUTF8 = octets repris tels quels (aucune double conversion). */
static Value fn_floadtext(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    int enc = file_arg_encoding(argCount, args, 1);
    const char* path = AS_CSTRING(args[0]);

    FILE* f = owl_fopen(path, "rb");
    if (f == NULL) { file_error("fChargeTexte", path); return OBJ_VAL(obj_copy_string("", 0)); }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size <= 0) {
        fclose(f);
        return OBJ_VAL(obj_copy_string("", 0));
    }
    /* Guard against files too large for our int-based string length */
    if (size > INT_MAX - 1) {
        fclose(f);
        return OBJ_VAL(obj_copy_string("", 0));
    }

    char* buf = ALLOCATE(char, (int)size + 1);
    size_t readBytes = fread(buf, 1, (size_t)size, f);
    buf[readBytes] = '\0';
    fclose(f);

    ObjString* str;
    if (enc == (int)OWL_ENC_UTF8) {
        str = obj_copy_string(buf, (int)readBytes);
    } else {
        int outLen = 0;
        unsigned char* out = owl_codec_decode((const unsigned char*)buf,
                                              (int)readBytes, enc, &outLen);
        str = obj_copy_string((const char*)out, outLen);
        free(out);
    }
    FREE_ARRAY(char, buf, (int)size + 1);
    owl_clear_error();
    return OBJ_VAL(str);
}

/* fSauveTexte(path, content [, encodage]) / fSaveText -> booléen.
 * Encode le contenu vers `encodage` avant écriture. Défaut encUTF8 =
 * octets UTF-8 internes tels quels. */
static Value fn_fsavetext(int argCount, Value* args) {
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    int enc = file_arg_encoding(argCount, args, 2);
    const char* path = AS_CSTRING(args[0]);
    ObjString* content = AS_STRING(args[1]);

    FILE* f = owl_fopen(path, "wb");
    if (f == NULL) { file_error("fSauveTexte", path); return BOOL_VAL(false); }

    bool ok;
    if (enc == (int)OWL_ENC_UTF8) {
        ok = fwrite(content->chars, 1, (size_t)content->length, f)
             == (size_t)content->length;
    } else {
        int outLen = 0;
        unsigned char* out = owl_codec_encode(content->chars, content->length,
                                              enc, &outLen);
        ok = fwrite(out, 1, (size_t)outLen, f) == (size_t)outLen;
        free(out);
    }
    fclose(f);
    if (!ok) { file_error("fSauveTexte (ecriture partielle)", path); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* ================================================================
 * DIRECTORY AND PATH OPERATIONS
 * ================================================================ */

static bool is_path_sep(char c) { return c == '/' || c == '\\'; }

/* fRepExiste(path) — directory exists? */
static Value fn_dir_exists(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    struct stat st;
    if (owl_stat(AS_CSTRING(args[0]), &st) != 0) return BOOL_VAL(false);
    return BOOL_VAL((st.st_mode & S_IFMT) == S_IFDIR);
}

/* fRepCree(path) — creates a directory; creates intermediate ones as needed. */
static Value fn_dir_create(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    const char* src = AS_CSTRING(args[0]);
    int len = AS_STRING(args[0])->length;
    char* path = (char*)malloc((size_t)len + 1);
    memcpy(path, src, (size_t)len);
    path[len] = 0;

    /* Skip a Windows drive prefix (e.g. "C:") so the intermediate loop never
     * tries to mkdir the drive itself — it isn't a directory, and from another
     * partition "C:" resolves to that drive's current working dir, yielding a
     * spurious Permission denied. First component created for "C:\a\b" is "C:\a". */
    int start = 0;
    if (len >= 2 && isalpha((unsigned char)path[0]) && path[1] == ':') start = 2;

    for (int i = start; i < len; i++) {
        if (is_path_sep(path[i]) && i > start) {
            char saved = path[i];
            path[i] = 0;
            struct stat st;
            if (owl_stat(path, &st) != 0) {
                if (owl_mkdir_one(path) != 0 && errno != EEXIST) {
                    file_error("fRepCree (intermediaire)", path);
                    path[i] = saved;
                    free(path);
                    return BOOL_VAL(false);
                }
            }
            path[i] = saved;
        }
    }
    struct stat st;
    bool ok = true;
    if (owl_stat(path, &st) != 0) {
        ok = (owl_mkdir_one(path) == 0);
        if (!ok) file_error("fRepCree", path);
    }
    free(path);
    if (ok) owl_clear_error();
    return BOOL_VAL(ok);
}

/* Recursively remove a directory and its contents. Used when fRepSupprime is
 * called with a truthy second argument. */
static bool rmdir_recursive(const char* path) {
    OwlDir* d = owl_opendir(path);
    if (d == NULL) return false;
    const char* name;
    while ((name = owl_readdir(d)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        char child[1024];
        snprintf(child, sizeof(child), "%s/%s", path, name);
        struct stat st;
        if (owl_stat(child, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR) {
            rmdir_recursive(child);
        } else {
            owl_remove(child);
        }
    }
    owl_closedir(d);
    return owl_rmdir(path) == 0;
}

/* fRepSupprime(path, [recursif]) — removes directory. If recursive flag is
 * truthy, also deletes contained files/subdirs. */
static Value fn_dir_remove(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    const char* path = AS_CSTRING(args[0]);
    bool recursive = false;
    if (argCount >= 2) value_to_bool(args[1], &recursive);
    bool ok = recursive ? rmdir_recursive(path) : (owl_rmdir(path) == 0);
    if (!ok) { file_error("fRepSupprime", path); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* Constantes options pour fListeRépertoire/fListeFichier/fCopieFichier.
 * Doc 3036062 / 3036058 / 3036004. */
#define FR_RECURSIF             0x0001  /* défaut pour fListe* */
#define FR_NON_RECURSIF         0x0002
#define FR_INTERRUPTIBLE        0x0004
#define FR_INFORMATION_COMPLETE 0x0008
#define FR_SANS_FICHIER_CACHE   0x0010
#define FR_SANS_REPERTOIRE_CACHE 0x0020

/* Constantes <Change> du callback fListeFichier (doc 1000024673). */
#define FL_FICHIER             0
#define FL_PREMIER_FICHIER     1
#define FL_CHANGE_REPERTOIRE   2

/* glob_match: simple wildcard match for filenames.
 * Pattern is a simple "*.ext" or "prefix*" glob (v1). No pattern = all. */
static bool glob_match(const char* name, const char* pattern) {
    if (pattern == NULL || pattern[0] == 0) return true;
    /* "*" single-segment glob: allow '*' anywhere. */
    const char* n = name;
    const char* p = pattern;
    const char* star_n = NULL;
    const char* star_p = NULL;
    while (*n) {
        if (*p == '*') { star_p = p++; star_n = n; continue; }
        if (*p == *n || *p == '?') { p++; n++; continue; }
        if (star_p != NULL) { p = star_p + 1; n = ++star_n; continue; }
        return false;
    }
    while (*p == '*') p++;
    return *p == 0;
}

/* Helper: append string + CRLF to a dynamic buffer. */
typedef struct { char* data; int len; int cap; } StringBuf;
static void sbuf_init(StringBuf* sb) { sb->data = NULL; sb->len = 0; sb->cap = 0; }
static void sbuf_free(StringBuf* sb) { free(sb->data); sb->data = NULL; sb->len = sb->cap = 0; }
static void sbuf_append(StringBuf* sb, const char* s, int n) {
    if (sb->len + n + 2 >= sb->cap) {
        int newCap = sb->cap < 256 ? 256 : sb->cap * 2;
        while (newCap < sb->len + n + 2) newCap *= 2;
        char* p = (char*)realloc(sb->data, (size_t)newCap);
        if (p == NULL) return;
        sb->data = p; sb->cap = newCap;
    }
    memcpy(sb->data + sb->len, s, (size_t)n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}
static void sbuf_append_rc(StringBuf* sb) { sbuf_append(sb, "\r\n", 2); }

/* Format d'une entrée frInformationComplète :
 *   <nom complet> + TAB + <taille> + TAB + <date AAAAMMJJHHmmSS> + TAB + <attrs>
 * Attrs : R/H/S/A combinaison style fAttribut. Implémentation simplifiée. */
static void format_full_info(StringBuf* sb, const char* fullPath, const struct stat* st) {
    sbuf_append(sb, fullPath, (int)strlen(fullPath));
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "\t%lld\t",
                     (long long)st->st_size);
    sbuf_append(sb, tmp, n);
    struct tm* t = localtime(&st->st_mtime);
    n = snprintf(tmp, sizeof(tmp), "%04d%02d%02d%02d%02d%02d",
                 (t->tm_year + 1900) % 10000,
                 (t->tm_mon + 1) & 0xFF,
                 t->tm_mday & 0xFF,
                 t->tm_hour & 0xFF,
                 t->tm_min & 0xFF,
                 t->tm_sec & 0xFF);
    sbuf_append(sb, tmp, n);
    /* Attributs : H si répertoire caché (commence par .), sinon vide */
    sbuf_append(sb, "\t", 1);
    /* Pas d'attributs Windows-style pleinement supportés sur Unix — on laisse vide */
}

/* Walker récursif partagé : invoque cb(fullPath, isDir, st, userdata).
 * Callback retourne true pour continuer, false pour arrêter (propagé
 * jusqu'à la sortie complète du walk). Distingue aussi premier-fichier
 * et changement de répertoire (signalés au callback via *changeOut). */
typedef bool (*DirEntryCb)(const char* dirPath, const char* baseName,
                           const char* fullPath, bool isDir, int change,
                           const struct stat* st, void* userdata);

static bool walk_directory_ex(const char* dirPath, bool recursive,
                              DirEntryCb cb, void* userdata,
                              bool* topFirst) {
    OwlDir* d = owl_opendir(dirPath);
    if (d == NULL) return true;
    const char* name;
    char childPath[1024];
    bool dirFirst = true;  /* premier fichier rencontré dans ce dirPath */
    while ((name = owl_readdir(d)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        snprintf(childPath, sizeof(childPath), "%s%c%s",
                 dirPath, PATH_SEP_CHAR, name);
        struct stat st;
        if (owl_stat(childPath, &st) != 0) continue;
        bool isDir = (st.st_mode & S_IFMT) == S_IFDIR;
        int change;
        if (topFirst != NULL && *topFirst) {
            change = FL_PREMIER_FICHIER; *topFirst = false; dirFirst = false;
        } else if (dirFirst) {
            change = FL_CHANGE_REPERTOIRE; dirFirst = false;
        } else {
            change = FL_FICHIER;
        }
        if (!cb(dirPath, name, childPath, isDir, change, &st, userdata)) {
            owl_closedir(d);
            return false;
        }
        if (recursive && isDir) {
            if (!walk_directory_ex(childPath, true, cb, userdata, topFirst)) {
                owl_closedir(d);
                return false;
            }
        }
    }
    owl_closedir(d);
    return true;
}

static void walk_directory(const char* dirPath, bool recursive,
                           DirEntryCb cb, void* userdata) {
    bool topFirst = true;
    walk_directory_ex(dirPath, recursive, cb, userdata, &topFirst);
}

/* fListeRépertoire callback context */
typedef struct {
    StringBuf sb;
    bool firstEntry;
    int flags;
} ListDirCtx;

static bool list_dir_cb(const char* dirPath, const char* baseName,
                        const char* fullPath, bool isDir, int change,
                        const struct stat* st, void* userdata) {
    (void)dirPath; (void)change;
    ListDirCtx* ctx = (ListDirCtx*)userdata;
    if (!isDir) return true;  /* fListeRépertoire : sous-dossiers SEULEMENT */
    if ((ctx->flags & FR_SANS_REPERTOIRE_CACHE)
            && entry_is_hidden(baseName, fullPath)) {
        return true;  /* répertoire caché filtré */
    }
    if (!ctx->firstEntry) sbuf_append_rc(&ctx->sb);
    if (ctx->flags & FR_INFORMATION_COMPLETE) {
        format_full_info(&ctx->sb, fullPath, st);
    } else {
        sbuf_append(&ctx->sb, fullPath, (int)strlen(fullPath));
    }
    ctx->firstEntry = false;
    return true;
}

/* Contexte callback (forme 2) — invoque proc(rep, fichier, change, ptr).
 * Retour proc Vrai → continue, Faux → arrêt. */
typedef struct {
    Value cbCallable;
    Value userPtr;
    int   count;       /* nombre d'entrées listées (résultat de la forme 2) */
    bool  filesOnly;   /* true = fListeFichier, false = fListeRépertoire */
    int   flags;       /* options fr* (FR_SANS_FICHIER_CACHE / FR_SANS_REPERTOIRE_CACHE) */
    const char* pattern;
} ListCallbackCtx;

/* Invoke user procedure. Returns false to abort the walk. */
static bool invoke_user_callback(ListCallbackCtx* ctx, const char* dirPath,
                                 const char* baseName, int change) {
    /* canon : <Chemin> contient toujours un séparateur final. */
    char repWithSep[1024];
    int dl = (int)strlen(dirPath);
    if (dl >= (int)sizeof(repWithSep) - 2) dl = (int)sizeof(repWithSep) - 2;
    memcpy(repWithSep, dirPath, (size_t)dl);
    if (dl == 0 || !is_path_sep(repWithSep[dl - 1])) {
        repWithSep[dl++] = PATH_SEP_CHAR;
    }
    repWithSep[dl] = '\0';

    vm_push(ctx->cbCallable);
    vm_push(OBJ_VAL(obj_copy_string(repWithSep, dl)));
    vm_push(OBJ_VAL(obj_copy_string(baseName, (int)strlen(baseName))));
    vm_push(INTEGER_VAL(change));
    vm_push(ctx->userPtr);
    InterpretResult r = vm_call_reentrant(ctx->cbCallable, 4);
    if (r != INTERPRET_OK) return false;
    Value ret = vm_pop();
    /* Vrai (ou int != 0) = continue, Faux (ou 0) = stop. */
    if (IS_BOOL(ret)) return AS_BOOL(ret);
    if (IS_INTEGER(ret)) return AS_INTEGER(ret) != 0;
    return true;  /* défaut conservateur : on continue */
}

static bool list_callback_cb(const char* dirPath, const char* baseName,
                             const char* fullPath, bool isDir, int change,
                             const struct stat* st, void* userdata) {
    (void)fullPath; (void)st;
    ListCallbackCtx* ctx = (ListCallbackCtx*)userdata;
    /* Filter par type d'entité */
    if (ctx->filesOnly && isDir) return true;
    if (!ctx->filesOnly && !isDir) return true;
    /* Pattern (uniquement fListeFichier) */
    if (ctx->pattern && !glob_match(baseName, ctx->pattern)) return true;
    /* Filtre cachés selon l'option fr* correspondante au type d'entité */
    int hiddenMask = ctx->filesOnly ? FR_SANS_FICHIER_CACHE : FR_SANS_REPERTOIRE_CACHE;
    if ((ctx->flags & hiddenMask) && entry_is_hidden(baseName, fullPath)) {
        return true;
    }
    ctx->count++;
    return invoke_user_callback(ctx, dirPath, baseName, change);
}

/* fListeRépertoire(<chemin> [, <options>])                            — forme 1
 * fListeRépertoire(<chemin>, <callback> [, <pointeur> [, <options>]]) — forme 2
 * Doc 3036062. */
static Value fn_dir_list(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    const char* dirPath = AS_CSTRING(args[0]);

    /* Forme 2 : 2e arg est callable */
    if (argCount >= 2 && IS_CALLABLE(args[1])) {
        ListCallbackCtx ctx;
        ctx.cbCallable = args[1];
        ctx.userPtr    = (argCount >= 3) ? args[2] : INTEGER_VAL(0);
        ctx.count      = 0;
        ctx.filesOnly  = false;
        ctx.pattern    = NULL;
        int flags = 0;
        if (argCount >= 4 && IS_INTEGER(args[3])) flags = (int)AS_INTEGER(args[3]);
        ctx.flags = flags;
        bool recursive = !(flags & FR_NON_RECURSIF);
        walk_directory(dirPath, recursive, list_callback_cb, &ctx);
        return INTEGER_VAL(ctx.count);
    }

    int flags = 0;
    if (argCount >= 2 && IS_INTEGER(args[1])) flags = (int)AS_INTEGER(args[1]);
    bool recursive = !(flags & FR_NON_RECURSIF);  /* récursif sauf opt-out */

    ListDirCtx ctx; sbuf_init(&ctx.sb);
    ctx.firstEntry = true;
    ctx.flags = flags;
    walk_directory(dirPath, recursive, list_dir_cb, &ctx);
    Value v = OBJ_VAL(obj_copy_string(ctx.sb.data ? ctx.sb.data : "", ctx.sb.len));
    sbuf_free(&ctx.sb);
    return v;
}

/* fListeFichier callback context */
typedef struct {
    StringBuf sb;
    bool firstEntry;
    int flags;
    const char* pattern;  /* glob pattern from path basename, NULL = match all */
} ListFileCtx;

static bool list_file_cb(const char* dirPath, const char* baseName,
                         const char* fullPath, bool isDir, int change,
                         const struct stat* st, void* userdata) {
    (void)dirPath; (void)change;
    ListFileCtx* ctx = (ListFileCtx*)userdata;
    if (isDir) return true;  /* fListeFichier : fichiers SEULEMENT */
    if (ctx->pattern && !glob_match(baseName, ctx->pattern)) return true;
    if ((ctx->flags & FR_SANS_FICHIER_CACHE)
            && entry_is_hidden(baseName, fullPath)) {
        return true;  /* fichier caché filtré */
    }
    if (!ctx->firstEntry) sbuf_append_rc(&ctx->sb);
    if (ctx->flags & FR_INFORMATION_COMPLETE) {
        format_full_info(&ctx->sb, fullPath, st);
    } else {
        sbuf_append(&ctx->sb, fullPath, (int)strlen(fullPath));
    }
    ctx->firstEntry = false;
    return true;
}

/* Sépare un raw "<dir>/<pattern>" en dir + pattern (NULL si pas de glob).
 * `dirPath` doit avoir au moins 1024 octets. */
static void split_path_pattern(const char* raw, char* dirPath, size_t dirCap,
                               const char** outPattern) {
    *outPattern = NULL;
    int rawLen = (int)strlen(raw);
    int sep = -1;
    for (int i = 0; i < rawLen; i++) {
        if (is_path_sep(raw[i])) sep = i;
    }
    if (sep >= 0 && (strchr(raw + sep + 1, '*') || strchr(raw + sep + 1, '?'))) {
        int n = sep > 0 ? sep : 1;
        if (n >= (int)dirCap) n = (int)dirCap - 1;
        memcpy(dirPath, raw, (size_t)n);
        dirPath[n] = '\0';
        *outPattern = raw + sep + 1;
    } else if (strchr(raw, '*') || strchr(raw, '?')) {
        snprintf(dirPath, dirCap, ".");
        *outPattern = raw;
    } else {
        int n = rawLen;
        if (n >= (int)dirCap) n = (int)dirCap - 1;
        memcpy(dirPath, raw, (size_t)n);
        dirPath[n] = '\0';
    }
}

/* fListeFichier(<chemin+pattern> [, <options>])                            — forme 1
 * fListeFichier(<chemin+pattern>, <callback> [, <pointeur> [, <options>]]) — forme 2
 * Doc 3036058. */
static Value fn_file_list(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    const char* raw = AS_CSTRING(args[0]);
    char dirPath[1024];
    const char* pattern = NULL;
    split_path_pattern(raw, dirPath, sizeof(dirPath), &pattern);

    /* Forme 2 : 2e arg est callable */
    if (argCount >= 2 && IS_CALLABLE(args[1])) {
        ListCallbackCtx ctx;
        ctx.cbCallable = args[1];
        ctx.userPtr    = (argCount >= 3) ? args[2] : INTEGER_VAL(0);
        ctx.count      = 0;
        ctx.filesOnly  = true;
        ctx.pattern    = pattern;
        int flags = 0;
        if (argCount >= 4 && IS_INTEGER(args[3])) flags = (int)AS_INTEGER(args[3]);
        ctx.flags = flags;
        bool recursive = !(flags & FR_NON_RECURSIF);
        walk_directory(dirPath, recursive, list_callback_cb, &ctx);
        return INTEGER_VAL(ctx.count);
    }

    int flags = 0;
    if (argCount >= 2 && IS_INTEGER(args[1])) flags = (int)AS_INTEGER(args[1]);
    bool recursive = !(flags & FR_NON_RECURSIF);

    ListFileCtx ctx; sbuf_init(&ctx.sb);
    ctx.firstEntry = true;
    ctx.flags = flags;
    ctx.pattern = pattern;
    walk_directory(dirPath, recursive, list_file_cb, &ctx);
    Value v = OBJ_VAL(obj_copy_string(ctx.sb.data ? ctx.sb.data : "", ctx.sb.len));
    sbuf_free(&ctx.sb);
    return v;
}

/* (constantes définies plus haut, avant fn_dir_list) */

static bool glob_match(const char* name, const char* pattern);

/* Does a path contain a glob wildcard? */
static bool path_has_wildcard(const char* s) {
    return strchr(s, '*') != NULL || strchr(s, '?') != NULL;
}

/* Single file copy helper (reused by glob path). Returns true on success. */
static bool file_copy_single_impl(const char* src, const char* dst) {
    FILE* in = owl_fopen(src, "rb");
    if (in == NULL) return false;
    FILE* out = owl_fopen(dst, "wb");
    if (out == NULL) { fclose(in); return false; }
    char buf[8192];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    }
    fclose(in); fclose(out);
    return ok;
}

/* Glob copy: copies files matching `pattern` in `srcDir` into `dstDir`.
 * With `recursive`, descends into subdirs (recreating tree under dstDir). */
static bool file_copy_glob(const char* srcDir, const char* pattern,
                           const char* dstDir, bool recursive) {
    /* Ensure dstDir exists */
    struct stat dstStat;
    if (owl_stat(dstDir, &dstStat) != 0) {
        if (owl_mkdir_one(dstDir) != 0 && errno != EEXIST) return false;
    }
    OwlDir* d = owl_opendir(srcDir);
    if (d == NULL) return false;
    const char* name;
    char childSrc[1024], childDst[1024];
    bool ok = true;
    while ((name = owl_readdir(d)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        snprintf(childSrc, sizeof(childSrc), "%s/%s", srcDir, name);
        snprintf(childDst, sizeof(childDst), "%s/%s", dstDir, name);
        struct stat st;
        if (owl_stat(childSrc, &st) != 0) continue;
        if ((st.st_mode & S_IFMT) == S_IFDIR) {
            if (recursive) {
                if (!file_copy_glob(childSrc, pattern, childDst, true)) ok = false;
            }
        } else if (glob_match(name, pattern)) {
            if (!file_copy_single_impl(childSrc, childDst)) ok = false;
        }
    }
    owl_closedir(d);
    return ok;
}

/* fCopieFichier(src, dst [, flags]) — doc 3036004.
 * Forme simple: src/dst = chemins fichier. Copie un fichier.
 * Forme glob  : src contient *, ? — copie tous les fichiers matchant
 *               le pattern dans dst (qui doit être un dossier).
 *               Avec flag `frRécursif`, descend dans les sous-dossiers. */
static Value fn_file_copy(int argCount, Value* args) {
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    const char* srcRaw = AS_CSTRING(args[0]);
    const char* dstRaw = AS_CSTRING(args[1]);
    int flags = 0;
    if (argCount >= 3 && IS_INTEGER(args[2])) flags = (int)AS_INTEGER(args[2]);

    if (path_has_wildcard(srcRaw)) {
        /* Split src into dir + pattern (last path component = pattern) */
        const char* lastSep = NULL;
        for (const char* p = srcRaw; *p; p++) {
            if (is_path_sep(*p)) lastSep = p;
        }
        char srcDir[1024];
        const char* pattern;
        if (lastSep == NULL) {
            snprintf(srcDir, sizeof(srcDir), ".");
            pattern = srcRaw;
        } else {
            int dl = (int)(lastSep - srcRaw);
            if (dl == 0) { srcDir[0] = PATH_SEP_CHAR; srcDir[1] = '\0'; }
            else {
                if (dl >= (int)sizeof(srcDir)) dl = (int)sizeof(srcDir) - 1;
                memcpy(srcDir, srcRaw, (size_t)dl);
                srcDir[dl] = '\0';
            }
            pattern = lastSep + 1;
        }
        /* Strip trailing separator from dst if any */
        char dst[1024];
        int dl = (int)strlen(dstRaw);
        if (dl >= (int)sizeof(dst)) dl = (int)sizeof(dst) - 1;
        memcpy(dst, dstRaw, (size_t)dl); dst[dl] = '\0';
        if (dl > 0 && is_path_sep(dst[dl - 1])) dst[dl - 1] = '\0';

        bool ok = file_copy_glob(srcDir, pattern, dst, (flags & FR_RECURSIF) != 0);
        if (!ok) { file_error("fCopieFichier (glob)", srcRaw); return BOOL_VAL(false); }
        owl_clear_error();
        return BOOL_VAL(true);
    }

    /* Single-file fallback — garder les labels "(source)" / "(destination)"
     * pour rester compatible avec les tests de message d'erreur existants. */
    FILE* in = owl_fopen(srcRaw, "rb");
    if (in == NULL) { file_error("fCopieFichier (source)", srcRaw); return BOOL_VAL(false); }
    FILE* out = owl_fopen(dstRaw, "wb");
    if (out == NULL) { file_error("fCopieFichier (destination)", dstRaw); fclose(in); return BOOL_VAL(false); }
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            file_error("fCopieFichier (ecriture)", dstRaw);
            fclose(in); fclose(out);
            return BOOL_VAL(false);
        }
    }
    fclose(in); fclose(out);
    owl_clear_error();
    return BOOL_VAL(true);
}

/* Type de lien pour fCréeLien. Valeurs internes (le canon WL ne fixe pas
 * de valeur numérique nommée). */
#define FLINK_PHYSICAL 1   /* hardlink : même inode, même disque requis */
#define FLINK_SYMBOLIC 2   /* vrai symlink cross-platform (pas un .lnk) */

/* Primitives OS de création de lien, gardées par plateforme et placées ici
 * plutôt que dans owl_os (hotspot de contention parallèle) :
 *   - POSIX : link() (hardlink), symlink() (symlink).
 *   - Windows : CreateHardLinkW / CreateSymbolicLinkW (NTFS only ; le symlink
 *     réclame SE_CREATE_SYMBOLIC_LINK_NAME — admin ou Developer Mode). */
#ifdef _WIN32
__declspec(dllimport) int __stdcall CreateHardLinkW(
    const wchar_t* lpFileName, const wchar_t* lpExistingFileName,
    void* lpSecurityAttributes);
__declspec(dllimport) unsigned char __stdcall CreateSymbolicLinkW(
    const wchar_t* lpSymlinkFileName, const wchar_t* lpTargetFileName,
    unsigned long dwFlags);
#endif

/* fCréeLien(cible, lien, type) -> booléen (doc 1000018876).
 * Crée un lien physique (fLienPhysique) ou symbolique (fLienSymbolique) vers
 * <cible> au chemin <lien>. Divergence assumée du canon : OWL crée un vrai
 * symlink cross-platform, pas un raccourci .lnk Windows ; les paramètres
 * <ligne de commande>/<répertoire de travail> spécifiques au .lnk sont écartés.
 * Échec (cible absente, privilège manquant pour un symlink…) = erreur propre :
 * ErreurDétectée à Vrai, retour Faux, aucun lien fantôme, aucune exception. */
static Value fn_fcree_lien(int argCount, Value* args) {
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) {
        file_error("fCr\xc3\xa9" "eLien", "?");
        return BOOL_VAL(false);
    }
    const char* cible = AS_CSTRING(args[0]);
    const char* lien  = AS_CSTRING(args[1]);
    int type = FLINK_SYMBOLIC;
    if (argCount >= 3) {
        if (IS_INTEGER(args[2])) type = (int)AS_INTEGER(args[2]);
        else if (IS_REAL(args[2])) type = (int)AS_REAL(args[2]);
    }

#ifdef _WIN32
    wchar_t* wTarget = owl_utf8_to_wide(cible);
    wchar_t* wLink   = owl_utf8_to_wide(lien);
    bool ok = false;
    if (wTarget != NULL && wLink != NULL) {
        if (type == FLINK_PHYSICAL) {
            ok = CreateHardLinkW(wLink, wTarget, NULL) != 0;
        } else {
            /* 0x2 = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE : autorise la
             * création sans admin si Developer Mode est actif. Sinon l'appel
             * échoue proprement (privilège manquant) — contrat erreur propre. */
            ok = CreateSymbolicLinkW(wLink, wTarget, 0x2) != 0;
        }
    }
    free(wTarget);
    free(wLink);
#else
    int rc = (type == FLINK_PHYSICAL) ? link(cible, lien) : symlink(cible, lien);
    bool ok = (rc == 0);
#endif

    if (!ok) { file_error("fCr\xc3\xa9" "eLien", lien); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* Options de fDécoupe / fRegroupe (combinables bit-à-bit). */
#define FDR_SUPPRIME_SOURCE      0x0001
#define FDR_SUPPRIME_DESTINATION 0x0002
/* Garde-fou : nombre maximal de morceaux produits par un découpage. */
#define FDR_MAX_PARTS            100000

/* fDécoupe(fichier, tailleMax [, fichierSortie [, option]]) -> entier.
 * Découpe <fichier> en morceaux de <tailleMax> octets au plus, nommés
 * <sortie>.001, <sortie>.002, … (indice sur 3 chiffres minimum). Le dernier
 * morceau peut être partiel. Retourne le nombre de morceaux créés, 0 sur
 * erreur. Lecture/écriture par blocs : jamais le fichier entier en mémoire. */
static Value fn_fsplit(int argCount, Value* args) {
    if (!IS_STRING(args[0])) { file_error("fDécoupe", "?"); return INTEGER_VAL(0); }
    const char* srcPath = AS_CSTRING(args[0]);
    if (argCount < 2 || !IS_INTEGER(args[1])) {
        file_error("fDécoupe (taille maximale)", srcPath); return INTEGER_VAL(0);
    }
    long long chunkSize = (long long)AS_INTEGER(args[1]);
    if (chunkSize <= 0) { file_error("fDécoupe (taille maximale)", srcPath); return INTEGER_VAL(0); }
    const char* outBase = srcPath;
    if (argCount >= 3 && IS_STRING(args[2]) && AS_STRING(args[2])->length > 0)
        outBase = AS_CSTRING(args[2]);
    int option = 0;
    if (argCount >= 4 && IS_INTEGER(args[3])) option = (int)AS_INTEGER(args[3]);

    FILE* in = owl_fopen(srcPath, "rb");
    if (in == NULL) { file_error("fDécoupe (source)", srcPath); return INTEGER_VAL(0); }

    char partPath[1200];
    char buf[65536];
    int partIndex = 0;
    bool failed = false;
    for (;;) {
        /* Reste-t-il des octets pour un nouveau morceau ? */
        int c = fgetc(in);
        if (c == EOF) break;
        ungetc(c, in);

        if (partIndex >= FDR_MAX_PARTS) {
            file_error("fDécoupe (trop de morceaux)", srcPath); failed = true; break;
        }
        partIndex++;
        snprintf(partPath, sizeof(partPath), "%s.%03d", outBase, partIndex);
        FILE* out = owl_fopen(partPath, "wb");
        if (out == NULL) { file_error("fDécoupe (sortie)", partPath); failed = true; break; }
        long long remaining = chunkSize;
        while (remaining > 0) {
            size_t want = (remaining < (long long)sizeof(buf)) ? (size_t)remaining : sizeof(buf);
            size_t n = fread(buf, 1, want, in);
            if (n == 0) break; /* fin de fichier atteinte au milieu d'un morceau */
            if (fwrite(buf, 1, n, out) != n) {
                file_error("fDécoupe (écriture)", partPath); failed = true; break;
            }
            remaining -= (long long)n;
        }
        fclose(out);
        if (failed) break;
    }
    fclose(in);
    if (failed) return INTEGER_VAL(0);
    if (option & FDR_SUPPRIME_SOURCE) owl_remove(srcPath);
    owl_clear_error();
    return INTEGER_VAL(partIndex);
}

/* fRegroupe(fichier [, fichierSortie [, option]]) -> entier.
 * Reconstruit un fichier à partir des morceaux <fichier>.001, .002, …
 * (<fichier> est la base, sans l'extension .001). Par défaut les morceaux
 * source sont conservés et une destination déjà présente provoque une
 * erreur ; fSupprimeDestination l'écrase, fSupprimeSource retire les
 * morceaux. Retourne le nombre de morceaux regroupés, 0 sur erreur. */
static Value fn_fmerge(int argCount, Value* args) {
    if (!IS_STRING(args[0])) { file_error("fRegroupe", "?"); return INTEGER_VAL(0); }
    const char* base = AS_CSTRING(args[0]);
    const char* outPath = base;
    if (argCount >= 2 && IS_STRING(args[1]) && AS_STRING(args[1])->length > 0)
        outPath = AS_CSTRING(args[1]);
    int option = 0;
    if (argCount >= 3 && IS_INTEGER(args[2])) option = (int)AS_INTEGER(args[2]);

    /* Destination déjà présente : erreur, sauf fSupprimeDestination. */
    FILE* existing = owl_fopen(outPath, "rb");
    if (existing != NULL) {
        fclose(existing);
        if (option & FDR_SUPPRIME_DESTINATION) {
            owl_remove(outPath);
        } else {
            file_error("fRegroupe (destination existante)", outPath);
            return INTEGER_VAL(0);
        }
    }

    FILE* out = owl_fopen(outPath, "wb");
    if (out == NULL) { file_error("fRegroupe (sortie)", outPath); return INTEGER_VAL(0); }

    char partPath[1200];
    char buf[65536];
    int partIndex = 0;
    bool failed = false;
    for (;;) {
        snprintf(partPath, sizeof(partPath), "%s.%03d", base, partIndex + 1);
        FILE* in = owl_fopen(partPath, "rb");
        if (in == NULL) break; /* plus de morceaux à regrouper */
        partIndex++;
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
            if (fwrite(buf, 1, n, out) != n) {
                file_error("fRegroupe (écriture)", outPath); failed = true; break;
            }
        }
        fclose(in);
        if (failed) break;
    }
    fclose(out);
    if (failed) return INTEGER_VAL(0);
    if (partIndex == 0) { file_error("fRegroupe (aucun morceau)", base); return INTEGER_VAL(0); }
    if (option & FDR_SUPPRIME_SOURCE) {
        for (int i = 1; i <= partIndex; i++) {
            snprintf(partPath, sizeof(partPath), "%s.%03d", base, i);
            owl_remove(partPath);
        }
    }
    owl_clear_error();
    return INTEGER_VAL(partIndex);
}

/* fRenomme(src, dst) / fDeplace — renames or moves (same filesystem). */
static Value fn_file_rename(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    if (owl_rename(AS_CSTRING(args[0]), AS_CSTRING(args[1])) != 0) {
        file_error("fRenomme", AS_CSTRING(args[0]));
        return BOOL_VAL(false);
    }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fRepEnCours([newPath]) — doc 3036006.
 *  - 0 arg : retourne le dossier courant (chaîne).
 *  - 1 arg (chaîne) : change le dossier courant (canon accepte les
 *    espaces de fin, qui sont strippés). Retourne le NOUVEAU dossier
 *    courant (la chaîne effectivement settée).
 * Note : la doc canon mélange getter/setter sous le même nom. */
static Value fn_dir_cwd(int argCount, Value* args) {
    if (argCount >= 1 && IS_STRING(args[0])) {
        ObjString* req = AS_STRING(args[0]);
        /* canon : strip espaces de fin sur le chemin (ex2 doc avec
         * "C:\MonRépertoire\    "). */
        int len = req->length;
        while (len > 0 && (req->chars[len - 1] == ' ' || req->chars[len - 1] == '\t')) len--;
        char path[1024];
        int copy = len < (int)sizeof(path) - 1 ? len : (int)sizeof(path) - 1;
        memcpy(path, req->chars, copy);
        path[copy] = '\0';
        if (owl_chdir(path) != 0) {
            file_error("fRepEnCours", path);
            return OBJ_VAL(obj_copy_string("", 0));
        }
        owl_clear_error();
        /* Fall through pour retourner le cwd actuel (le canon retourne
         * la nouvelle valeur). */
    }
    char buf[1024];
    if (owl_getcwd(buf, sizeof(buf)) == NULL) return OBJ_VAL(obj_copy_string("", 0));
    return OBJ_VAL(obj_copy_string(buf, (int)strlen(buf)));
}

/* fChangeRepertoire(path) -> bool */
static Value fn_dir_chdir(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    if (owl_chdir(AS_CSTRING(args[0])) != 0) {
        file_error("fChangeRepertoire", AS_CSTRING(args[0]));
        return BOOL_VAL(false);
    }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fExtraitChemin(path, mode) — slice a path. Mode values are declared as
 * an OwlEnum below (E_fExtraitPartie) so LSP completion and the compile
 * checker know exactly which constants are accepted. */
static const char* const E_fExtraitPartie_values[] = {
    "fDisque", "fRepertoire", "fFichier", "fExtension",
    NULL
};
const OwlEnum E_fExtraitPartie = {
    .name="fExtraitPartie", .nameEN="fExtractPart", .category="Fichiers",
    .descFR="Composants extractibles d'un chemin par fExtraitChemin. Combinable: fDisque + fRepertoire.",
    .descEN="Path components extractible by fExtraitChemin. Combinable: fDisque + fRepertoire.",
    .values=E_fExtraitPartie_values, .combinable=true
};

/* fExtraitChemin mode bits — combinable (fDisque + fRepertoire, fFichier + fExtension, etc.) */
/* Divergence canon assumee : le canon declare fDisque indisponible hors
 * Windows. OWL le conserve sur toutes les plateformes ; sur un chemin sans
 * lettre de lecteur (cas POSIX) fExtraitChemin(..., fDisque) renvoie "". */
#define OWL_EXT_DISQUE     0x01   /* fDisque    — drive letter (Windows), "" si absent */
#define OWL_EXT_REPERTOIRE 0x02   /* fRepertoire — directory path */
#define OWL_EXT_FICHIER    0x04   /* fFichier   — filename without extension */
#define OWL_EXT_EXTENSION  0x08   /* fExtension — extension with dot */

static const OwlConstDef FEXTRAIT_CONSTS[] = {
    /* canon official names */
    {"fDisque",              "Fichiers", INTEGER_VAL(OWL_EXT_DISQUE),     "lettre de lecteur (Windows)", "drive letter (Windows)", "fDrive"},
    {"fRepertoire",          "Fichiers", INTEGER_VAL(OWL_EXT_REPERTOIRE), "chemin du répertoire",        "directory path", "fDirectory"},
    {"fFichier",             "Fichiers", INTEGER_VAL(OWL_EXT_FICHIER),    "nom de fichier sans extension","filename without extension", "fFile"},
    {"fExtension",           "Fichiers", INTEGER_VAL(OWL_EXT_EXTENSION),  "extension avec point",        "extension with dot", "fExtension"},
};

static const OwlEnum* const FILE_ENUMS[] = { &E_fExtraitPartie };

static Value fn_path_extract(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    const char* p = AS_CSTRING(args[0]);
    int len = AS_STRING(args[0])->length;
    int mode = 0;
    if (IS_INTEGER(args[1])) mode = (int)AS_INTEGER(args[1]);

    /* Find: last separator index, drive end, last dot after last sep.
     * drive_end = index of last char of drive prefix (C: or \\server\share). */
    int sep = -1, dot = -1, drive_end = -1;
    if (len >= 2 && p[1] == ':') drive_end = 1; /* "C:" → drive_end=1 */
    else if (len >= 2 && is_path_sep(p[0]) && is_path_sep(p[1])) {
        /* UNC: \\server\share — drive_end points to the last char of share */
        int i = 2;
        while (i < len && !is_path_sep(p[i])) i++; /* skip server */
        if (i < len) {
            i++; /* skip separator */
            while (i < len && !is_path_sep(p[i])) i++; /* skip share */
            drive_end = i - 1; /* index of last char of share */
        }
    }
    for (int i = 0; i < len; i++) {
        if (is_path_sep(p[i])) { sep = i; dot = -1; }
        else if (p[i] == '.') { dot = i; }
    }

    /* Build result by OR-ing requested components */
    char out[1024]; int oi = 0;

    if (mode & OWL_EXT_DISQUE) {
        /* drive_end already located: "C:" (1) or "\\server\share" (>1).
         * Emit p[0..drive_end]. */
        if (drive_end >= 0) {
            int n = drive_end + 1;
            if (n + oi < 1020) { memcpy(out + oi, p, (size_t)n); oi += n; }
        }
    }

    if (mode & OWL_EXT_REPERTOIRE) {
        /* portion between drive and last separator (inclusive of last sep) */
        int start = (drive_end >= 0) ? drive_end + 1 : 0;
        int end   = (sep >= 0) ? sep + 1 : 0;
        if (end > start) {
            int n = end - start;
            if (oi + n < 1020) { memcpy(out + oi, p + start, (size_t)n); oi += n; }
        }
    }

    if (mode & OWL_EXT_FICHIER) {
        int start = sep + 1;
        int end   = (dot > sep) ? dot : len;
        int n = end - start;
        if (n > 0 && oi + n < 1020) { memcpy(out + oi, p + start, (size_t)n); oi += n; }
    }

    if (mode & OWL_EXT_EXTENSION) {
        if (dot > sep) {
            int n = len - dot;
            if (oi + n < 1020) { memcpy(out + oi, p + dot, (size_t)n); oi += n; }
        }
    }

    out[oi] = '\0';
    return OBJ_VAL(obj_copy_string(out, oi));
}

/* fContentType(chemin) — type MIME deduit de l'extension du fichier.
 * Divergence canon assumee (decision ticket ) : une extension
 * inconnue ou absente renvoie "application/octet-stream" la ou le canon
 * renvoie "" — repli explicite plus utile cote HTTP/web. */
static Value fn_fcontent_type(int argCount, Value* args) {
    (void)argCount;
    const char* mime = "application/octet-stream";
    if (IS_STRING(args[0])) mime = owl_mime_type_from_path(AS_CSTRING(args[0]));
    return OBJ_VAL(obj_copy_string(mime, (int)strlen(mime)));
}

/* fEstUneImage(chemin|buffer) — reniflage par octets de signature.
 * Buffer : analyse directe. Chemin : lit les premiers octets du fichier.
 * Fichier absent / argument invalide -> Faux. Le test porte sur le
 * contenu reel, pas sur l'extension. */
#define OWL_IMG_SNIFF_BYTES 16
static Value fn_fest_une_image(int argCount, Value* args) {
    (void)argCount;
    if (IS_BUFFER(args[0])) {
        ObjBuffer* b = AS_BUFFER(args[0]);
        return BOOL_VAL(owl_mime_sniff_is_image(b->bytes, (size_t)b->length) != 0);
    }
    if (IS_STRING(args[0])) {
        FILE* f = owl_fopen(AS_CSTRING(args[0]), "rb");
        if (f == NULL) { owl_clear_error(); return BOOL_VAL(false); }
        unsigned char head[OWL_IMG_SNIFF_BYTES];
        size_t n = fread(head, 1, sizeof head, f);
        fclose(f);
        owl_clear_error();
        return BOOL_VAL(owl_mime_sniff_is_image(head, n) != 0);
    }
    return BOOL_VAL(false);
}

/* fRepExe() -> répertoire contenant l'exécutable en cours.
 * Chemin absolu, SANS séparateur final (aligné canon). Le chemin de l'exécutable
 * (potentiellement accentué) est résolu par owl_module_path (GetModuleFileNameW
 * sous Windows), seule frontière OS autorisée. */
static Value fn_dir_exe(int argCount, Value* args) {
    (void)argCount; (void)args;
    char buf[1024];
    int n = owl_module_path(buf, (int)sizeof(buf));
    if (n <= 0) return OBJ_VAL(obj_copy_string("", 0));
    /* Retire le nom de fichier : tronque au dernier séparateur. */
    int cut = -1;
    for (int i = 0; i < n; i++) {
        if (buf[i] == PATH_SEP_CHAR || buf[i] == PATH_SEP_ALT) cut = i;
    }
    if (cut < 0) return OBJ_VAL(obj_copy_string(buf, n));  /* pas de séparateur */
    /* cut = index du dernier séparateur : le répertoire s'arrête juste avant. */
    return OBJ_VAL(obj_copy_string(buf, cut));
}

/* fRepTemp() -> répertoire temporaire système, se terminant TOUJOURS par un
 * séparateur (canon : « ce chemin se termine par le caractère séparateur »).
 * Un chemin brut sans séparateur casse la concaténation idiomatique
 * fRepTemp() + "fichier" : sur un FS dont la racine n'est pas inscriptible
 * (Linux /tmp -> /tmpfichier à la racine), l'écriture échoue. */
static Value fn_dir_temp(int argCount, Value* args) {
    (void)argCount; (void)args;
    const char* t = owl_getenv("TEMP");
    if (t == NULL) t = owl_getenv("TMP");
    if (t == NULL) t = owl_getenv("TMPDIR");
    if (t == NULL) t = "/tmp";
    size_t n = strlen(t);
    /* Garantit exactement un séparateur final (ne double pas si déjà présent,
     * quelle que soit la graphie du séparateur). */
    char buf[1024];
    if (n > 0 && (t[n - 1] == PATH_SEP_CHAR || t[n - 1] == PATH_SEP_ALT)) {
        snprintf(buf, sizeof buf, "%s", t);
    } else {
        snprintf(buf, sizeof buf, "%s%c", t, PATH_SEP_CHAR);
    }
    return OBJ_VAL(obj_copy_string(buf, (int)strlen(buf)));
}

/* ================================================================
 * RÉPERTOIRES DE DONNÉES SYSTÈME (fDisqueEnCours, fRepGlobal*, fRepDonnées*)
 * Aucun effet de bord disque : ces natives CALCULENT un chemin, elles ne
 * créent aucun dossier. Chemins absolus, sans séparateur final.
 * ================================================================ */

/* Nom d'application (segment <app> de fRepDonnées*) — cf. stdlib_parametre.c :
 * identifiant du bloc Projet vivant, sinon nom du fichier lancé, sinon "owl". */
extern void owl_program_name(char* out, int outSize);

/* Racine des données applicatives propres à l'utilisateur courant. */
static void data_root_user(char* out, int outSize) {
#if defined(_WIN32)
    const char* p = owl_getenv("APPDATA");
    snprintf(out, (size_t)outSize, "%s", (p != NULL && p[0] != '\0') ? p : "");
#elif defined(__APPLE__)
    const char* home = owl_getenv("HOME");
    snprintf(out, (size_t)outSize, "%s/Library/Application Support",
             (home != NULL) ? home : "");
#else
    const char* xdg = owl_getenv("XDG_DATA_HOME");
    if (xdg != NULL && xdg[0] != '\0') {
        snprintf(out, (size_t)outSize, "%s", xdg);
    } else {
        const char* home = owl_getenv("HOME");
        snprintf(out, (size_t)outSize, "%s/.local/share", (home != NULL) ? home : "");
    }
#endif
}

/* Racine des données applicatives partagées entre tous les utilisateurs. */
static void data_root_common(char* out, int outSize) {
#if defined(_WIN32)
    const char* p = owl_getenv("PROGRAMDATA");
    snprintf(out, (size_t)outSize, "%s",
             (p != NULL && p[0] != '\0') ? p : "C:\\ProgramData");
#elif defined(__APPLE__)
    snprintf(out, (size_t)outSize, "/Library/Application Support");
#else
    snprintf(out, (size_t)outSize, "/usr/local/share");
#endif
}

/* fDisqueEnCours() -> identifiant du disque / de la racine du répertoire
 * courant. Windows : lettre de lecteur suivie de ':' (ex "C:"). POSIX : "/". */
static Value fn_current_drive(int argCount, Value* args) {
    (void)argCount; (void)args;
#if defined(_WIN32)
    char buf[1024];
    if (owl_getcwd(buf, sizeof(buf)) == NULL || buf[0] == '\0')
        return OBJ_VAL(obj_copy_string("", 0));
    if (buf[1] == ':') return OBJ_VAL(obj_copy_string(buf, 2));
    return OBJ_VAL(obj_copy_string("/", 1));  /* chemin UNC sans lettre */
#else
    return OBJ_VAL(obj_copy_string("/", 1));
#endif
}

/* fRepGlobalUtilisateur() -> racine des données applicatives de l'utilisateur. */
static Value fn_global_dir_user(int argCount, Value* args) {
    (void)argCount; (void)args;
    char buf[1024];
    data_root_user(buf, (int)sizeof(buf));
    return OBJ_VAL(obj_copy_string(buf, (int)strlen(buf)));
}

/* fRepGlobalCommun() -> racine des données applicatives tous-utilisateurs. */
static Value fn_global_dir_common(int argCount, Value* args) {
    (void)argCount; (void)args;
    char buf[1024];
    data_root_common(buf, (int)sizeof(buf));
    return OBJ_VAL(obj_copy_string(buf, (int)strlen(buf)));
}

/* fRepDonnéesUtilisateur() -> <fRepGlobalUtilisateur>/<app>. */
static Value fn_data_dir_user(int argCount, Value* args) {
    (void)argCount; (void)args;
    char root[1024];
    data_root_user(root, (int)sizeof(root));
    char app[256];
    owl_program_name(app, (int)sizeof(app));
    char out[1300];
    snprintf(out, sizeof(out), "%s%c%s", root, PATH_SEP_CHAR, app);
    return OBJ_VAL(obj_copy_string(out, (int)strlen(out)));
}

/* fRepDonnéesCommun() -> <fRepGlobalCommun>/<app>. */
static Value fn_data_dir_common(int argCount, Value* args) {
    (void)argCount; (void)args;
    char root[1024];
    data_root_common(root, (int)sizeof(root));
    char app[256];
    owl_program_name(app, (int)sizeof(app));
    char out[1300];
    snprintf(out, sizeof(out), "%s%c%s", root, PATH_SEP_CHAR, app);
    return OBJ_VAL(obj_copy_string(out, (int)strlen(out)));
}

/* ================================================================
 * RESSOURCES PROJET (, )
 * Les ressources sont declarees dans le champ Ressources du bloc Projet
 * (projet.owl) : chemins relatifs a la frontiere projet, cle d'acces = nom de
 * fichier. Au runtime (owl run / owl test) le cwd est la frontiere projet, donc
 * les chemins relatifs declares resolvent directement sur disque. L'embarquement
 * des octets dans l'exe final au build est un lot ulterieur (LOT 2).
 * ================================================================ */

/* Resout un nom de ressource (basename) vers son chemin relatif declare.
 * NULL si aucune ressource de ce nom n'est declaree. */
static const char* ressource_resolve_path(const char* name) {
    int n = compiler_projet_ressources_count();
    for (int i = 0; i < n; i++) {
        const char* base = compiler_projet_ressources_name(i);
        if (base != NULL && strcmp(base, name) == 0)
            return compiler_projet_ressources_path(i);
    }
    return NULL;
}

/* Lit l'integralite d'un fichier en memoire. Retourne un bloc alloue (a free par
 * le caller) + ecrit la taille dans *outLen, ou NULL en cas d'echec (errno
 * positionne par owl_fopen). Passe par owl_fopen (frontiere OS wide UTF-8). */
static unsigned char* ressource_read_all(const char* path, long* outLen) {
    FILE* f = owl_fopen(path, "rb");
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > INT_MAX) { fclose(f); return NULL; }
    unsigned char* buf = (unsigned char*)malloc((size_t)(sz > 0 ? sz : 1));
    if (buf == NULL) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    *outLen = (long)rd;
    return buf;
}

/* tinfl est fourni par miniz (linke dans owl_core : natives de compression).
 * Forward-declare le seul symbole requis plutot que d'inclure miniz.h ici. */
extern void* tinfl_decompress_mem_to_heap(const void* pSrc_buf,
    size_t src_buf_len, size_t* pOut_len, int flags);

/*  LOT 2 — tente de charger une ressource depuis le store EMBARQUE (exe
 * owl-build soudE, dont les fichiers disque sont absents sur la machine cible).
 * Retourne un bloc alloue (a free par le caller, comme ressource_read_all) +
 * taille dans *outLen, ou NULL si la ressource n'est PAS embarquee (registre vide
 * en owl run/test, ou blob corrompu) -> le caller retombe sur la lecture disque. */
static unsigned char* ressource_read_embedded(const char* name, long* outLen) {
    const OwlEmbeddedResource* emb = owl_resource_embedded_find(name);
    if (emb == NULL) return NULL;
    if (emb->origLen == 0) {
        /* Ressource vide embarquee : jamais inflatee (bloc d'1 octet, taille 0). */
        unsigned char* z = (unsigned char*)malloc(1);
        if (z == NULL) return NULL;
        *outLen = 0;
        return z;
    }
    size_t plainLen = 0;
    void* plain = tinfl_decompress_mem_to_heap(emb->deflated, (size_t)emb->compLen,
                                               &plainLen, 0 /* raw deflate */);
    if (plain == NULL || plainLen != (size_t)emb->origLen) {
        free(plain);
        return NULL;   /* blob corrompu -> fallback disque */
    }
    *outLen = (long)plainLen;
    return (unsigned char*)plain;
}

/* Cree un repertoire et ses parents (idempotent, meme logique que fRepCree).
 * Retourne false sur echec reel (autre que "existe deja"). */
static bool ressource_mkdirs(const char* dir) {
    if (dir == NULL || dir[0] == '\0') return true;
    size_t len = strlen(dir);
    char* path = (char*)malloc(len + 1);
    if (path == NULL) return false;
    memcpy(path, dir, len + 1);
    size_t start = 0;
    if (len >= 2 && isalpha((unsigned char)path[0]) && path[1] == ':') start = 2;
    for (size_t i = start; i < len; i++) {
        if (is_path_sep(path[i]) && i > start) {
            char saved = path[i];
            path[i] = '\0';
            struct stat st;
            if (owl_stat(path, &st) != 0
                    && owl_mkdir_one(path) != 0 && errno != EEXIST) {
                free(path);
                return false;
            }
            path[i] = saved;
        }
    }
    struct stat st;
    bool ok = true;
    if (owl_stat(path, &st) != 0) ok = (owl_mkdir_one(path) == 0 || errno == EEXIST);
    free(path);
    return ok;
}

/* fChargeRessource(nom) / fLoadResource -> buffer. Charge le contenu de la
 * ressource declaree dont le nom de fichier est `nom`. Nom non declare :
 * ErreurDetectee + buffer vide (fail-loud, jamais un vide silencieux). */
static Value fn_fcharge_ressource(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_buffer_empty(0));
    const char* name = AS_CSTRING(args[0]);
    const char* rel  = ressource_resolve_path(name);
    if (rel == NULL) {
        owl_emit_native_error(E_NATIVE_RESSOURCE_NON_DECLAREE, "fChargeRessource",
                              "native", "fChargeRessource", "name", name, NULL);
        return OBJ_VAL(obj_buffer_empty(0));
    }
    long len = 0;
    /* LOT 2 : store embarquE d'abord (exe owl-build), repli disque sinon. */
    unsigned char* data = ressource_read_embedded(name, &len);
    if (data == NULL) data = ressource_read_all(rel, &len);
    if (data == NULL) {
        file_error("fChargeRessource", rel);
        return OBJ_VAL(obj_buffer_empty(0));
    }
    ObjBuffer* out = obj_new_buffer(data, (int)len);
    free(data);
    owl_clear_error();
    return OBJ_VAL(out);
}

/* fExtraitRessource(nom [, destination]) / fExtractResource -> booleen. Extrait
 * la ressource declaree vers un fichier disque (confort = Charge + sauvegarde).
 * Destination (alignee canon) :
 *   - repertoire existant : extraction dedans, fichier au nom de la ressource ;
 *   - chemin de fichier : ecrit la (repertoires parents crees au besoin, fichier
 *     existant ecrase) ;
 *   - omise ou chaine vide : repertoire de donnees utilisateur, fichier au nom
 *     de la ressource (PAS le dossier projet, divergerait du canon).
 * Nom non declare : ErreurDetectee + Faux. */
static Value fn_fextrait_ressource(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    const char* name = AS_CSTRING(args[0]);
    const char* rel  = ressource_resolve_path(name);
    if (rel == NULL) {
        owl_emit_native_error(E_NATIVE_RESSOURCE_NON_DECLAREE, "fExtraitRessource",
                              "native", "fExtraitRessource", "name", name, NULL);
        return BOOL_VAL(false);
    }

    char destPath[1300];
    const char* destArg = (argCount >= 2 && IS_STRING(args[1]))
                              ? AS_CSTRING(args[1]) : NULL;
    if (destArg == NULL || destArg[0] == '\0') {
        /* Defaut : <repertoire de donnees utilisateur>/<nom ressource>. */
        char root[1024];
        data_root_user(root, (int)sizeof(root));
        char app[256];
        owl_program_name(app, (int)sizeof(app));
        char dir[1300];
        snprintf(dir, sizeof(dir), "%s%c%s", root, PATH_SEP_CHAR, app);
        if (!ressource_mkdirs(dir)) { file_error("fExtraitRessource", dir); return BOOL_VAL(false); }
        snprintf(destPath, sizeof(destPath), "%s%c%s", dir, PATH_SEP_CHAR, name);
    } else {
        struct stat st;
        if (owl_stat(destArg, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR) {
            /* Repertoire existant : fichier au nom de la ressource dedans. */
            snprintf(destPath, sizeof(destPath), "%s%c%s", destArg, PATH_SEP_CHAR, name);
        } else {
            /* Chemin de fichier : cree les repertoires parents au besoin. */
            snprintf(destPath, sizeof(destPath), "%s", destArg);
            char dirBuf[1300];
            snprintf(dirBuf, sizeof(dirBuf), "%s", destPath);
            char* lastSep = NULL;
            for (char* p = dirBuf; *p != '\0'; p++) {
                if (is_path_sep(*p)) lastSep = p;
            }
            if (lastSep != NULL) {
                *lastSep = '\0';
                if (dirBuf[0] != '\0' && !ressource_mkdirs(dirBuf)) {
                    file_error("fExtraitRessource", dirBuf);
                    return BOOL_VAL(false);
                }
            }
        }
    }

    long len = 0;
    /* LOT 2 : store embarquE d'abord (exe owl-build), repli disque sinon. */
    unsigned char* data = ressource_read_embedded(name, &len);
    if (data == NULL) data = ressource_read_all(rel, &len);
    if (data == NULL) { file_error("fExtraitRessource", rel); return BOOL_VAL(false); }
    FILE* out = owl_fopen(destPath, "wb");
    if (out == NULL) { free(data); file_error("fExtraitRessource", destPath); return BOOL_VAL(false); }
    size_t wr = fwrite(data, 1, (size_t)len, out);
    fclose(out);
    free(data);
    if (wr != (size_t)len) { file_error("fExtraitRessource", destPath); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fListeRessource() / fListResource -> tableau de chaines. Enumere les noms de
 * fichier des ressources declarees (ordre de declaration). */
static Value fn_fliste_ressource(int argCount, Value* args) {
    (void)argCount; (void)args;
    ObjArray* arr = obj_new_array();
    vm_push(OBJ_VAL(arr));  /* root : obj_copy_string ci-dessous peut GC */
    int n = compiler_projet_ressources_count();
    for (int i = 0; i < n; i++) {
        const char* name = compiler_projet_ressources_name(i);
        if (name == NULL) continue;
        ObjString* s = obj_copy_string(name, (int)strlen(name));
        obj_array_push(arr, OBJ_VAL(s));
    }
    vm_pop();  /* arr */
    return OBJ_VAL(arr);
}

/* ================================================================
 * BINARY I/O & POSITIONING (fLit, fPositionne, fChargeBuffer, fSauveBuffer,
 * fAjouteTexte, fAjouteBuffer, fCree, fChangeTaille)
 * ================================================================ */

/* fLit(handle, taille) — read exactly `taille` bytes, return them as a
 * binary-safe string. Returns "" at EOF. */
static Value fn_fread_bytes(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int taille = 0;
    if (IS_INTEGER(args[1])) taille = (int)AS_INTEGER(args[1]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot] || taille <= 0) {
        return OBJ_VAL(obj_copy_string("", 0));
    }
    char* buf = (char*)malloc((size_t)taille);
    if (buf == NULL) return OBJ_VAL(obj_copy_string("", 0));
    size_t n = fread(buf, 1, (size_t)taille, openFiles[slot]);
    Value v = OBJ_VAL(obj_copy_string(buf, (int)n));
    free(buf);
    return v;
}

/* fCrée(path) — doc 3036042. Crée un fichier externe et l'ouvre en
 * lecture/écriture. Retourne un FichierDisque (ou NIL si échec).
 * Équivalent à fOuvre(path, foCreation). Miroir de fn_fopen : produit un
 * slot bas-niveau puis le wrappe en instance FichierDisque. */
static Value fn_fcreate(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return NIL_VAL;
    const char* path = AS_CSTRING(args[0]);
    int slot = alloc_file_slot();
    if (slot < 0) {
        owl_emit_native_error(E_NATIVE_IO_TOO_MANY_OPEN, "fCrée",
                              "native", "fCrée",
                              NULL);
        return NIL_VAL;
    }
    FILE* f = owl_fopen(path, "w+b");  /* create/truncate + read-write */
    if (f == NULL) { file_error("fCree", path); return NIL_VAL; }
    openFiles[slot] = f;
    fileSlotUsed[slot] = true;
    size_t plen = strlen(path);
    if (plen < sizeof(openFilePaths[slot])) memcpy(openFilePaths[slot], path, plen + 1);
    else openFilePaths[slot][0] = '\0';
    owl_clear_error();
    return parse_to_fichierdisque(INTEGER_VAL(slot + 1));
}

/* fChangeTaille(handle, newSize) — truncate/extend. */
static Value fn_ftruncate(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int64_t newSize = 0;
    if (IS_INTEGER(args[1])) newSize = AS_INTEGER(args[1]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) {
        owl_emit_native_error(E_NATIVE_IO_INVALID_HANDLE, "fChangeTaille",
                              "native", "fChangeTaille",
                              NULL);
        return BOOL_VAL(false);
    }
    FILE* f = openFiles[slot];
    fflush(f);
    int rc;
#ifdef _WIN32
    rc = _chsize_s(_fileno(f), newSize);
#else
    rc = ftruncate(fileno(f), (off_t)newSize);
#endif
    if (rc != 0) { file_error("fChangeTaille", NULL); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fAjouteTexte(path, texte [, encodage]) — append text to a file.
 * Encode le texte vers `encodage` avant ajout. Défaut encUTF8 = octets
 * UTF-8 internes tels quels. */
static Value fn_fappend_text(int argCount, Value* args) {
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    int enc = file_arg_encoding(argCount, args, 2);
    FILE* f = owl_fopen(AS_CSTRING(args[0]), "ab");
    if (f == NULL) { file_error("fAjouteTexte", AS_CSTRING(args[0])); return BOOL_VAL(false); }
    ObjString* s = AS_STRING(args[1]);
    bool ok;
    if (enc == (int)OWL_ENC_UTF8) {
        ok = fwrite(s->chars, 1, (size_t)s->length, f) == (size_t)s->length;
    } else {
        int outLen = 0;
        unsigned char* out = owl_codec_encode(s->chars, s->length, enc, &outLen);
        ok = fwrite(out, 1, (size_t)outLen, f) == (size_t)outLen;
        free(out);
    }
    fclose(f);
    if (!ok) { file_error("fAjouteTexte (ecriture partielle)", AS_CSTRING(args[0])); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fInsèreTexteAuDébut(path, texte) / fInsertTextAtBeginning — insère un texte
 * en tête d'un fichier sans écraser le contenu déjà présent : l'ancien contenu
 * est décalé après le texte inséré. Le fichier est créé s'il n'existe pas.
 * Octets UTF-8 tels quels — un préfixe accentué décale bien toute la suite. */
static Value fn_finsert_text_begin(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    const char* path = AS_CSTRING(args[0]);
    ObjString* prefix = AS_STRING(args[1]);

    /* Relire le contenu existant (vide si le fichier n'existe pas encore). */
    unsigned char* old = NULL;
    long oldLen = 0;
    FILE* in = owl_fopen(path, "rb");
    if (in != NULL) {
        fseek(in, 0, SEEK_END);
        oldLen = ftell(in);
        fseek(in, 0, SEEK_SET);
        if (oldLen > 0) {
            old = (unsigned char*)malloc((size_t)oldLen);
            if (old == NULL || fread(old, 1, (size_t)oldLen, in) != (size_t)oldLen) {
                free(old); fclose(in);
                file_error("fInsèreTexteAuDébut", path);
                return BOOL_VAL(false);
            }
        }
        fclose(in);
    }

    FILE* out = owl_fopen(path, "wb");
    if (out == NULL) {
        free(old);
        file_error("fInsèreTexteAuDébut", path);
        return BOOL_VAL(false);
    }
    bool ok = fwrite(prefix->chars, 1, (size_t)prefix->length, out) == (size_t)prefix->length;
    if (ok && oldLen > 0) {
        ok = fwrite(old, 1, (size_t)oldLen, out) == (size_t)oldLen;
    }
    fclose(out);
    free(old);
    if (!ok) { file_error("fInsèreTexteAuDébut (ecriture partielle)", path); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fAjouteBuffer(path, buffer) — append buffer bytes to a file. */
static Value fn_fappend_buffer(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    const void* data = NULL; int len = 0;
    if (IS_BUFFER(args[1])) {
        ObjBuffer* b = AS_BUFFER(args[1]);
        data = b->bytes; len = b->length;
    } else if (IS_STRING(args[1])) {
        ObjString* s = AS_STRING(args[1]);
        data = s->chars; len = s->length;
    } else {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "fAjouteBuffer",
                              "native", "fAjouteBuffer",
                              "arg", "2",
                              "expected", "buffer ou chaîne",
                              "actual", "autre type",
                              NULL);
        return BOOL_VAL(false);
    }
    FILE* f = owl_fopen(AS_CSTRING(args[0]), "ab");
    if (f == NULL) { file_error("fAjouteBuffer", AS_CSTRING(args[0])); return BOOL_VAL(false); }
    size_t n = fwrite(data, 1, (size_t)len, f);
    fclose(f);
    if (n != (size_t)len) { file_error("fAjouteBuffer (ecriture partielle)", AS_CSTRING(args[0])); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fChargeBuffer(path [, offset [, length]]) -> buffer with file contents
 * offset: position de départ (octets depuis le début, défaut 0)
 * length: nombre d'octets max à lire (défaut: jusqu'à la fin) */
static Value fn_fload_buffer(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_buffer_empty(0));
    long offset = 0, length = -1;
    if (argCount >= 2 && IS_INTEGER(args[1])) offset = (long)AS_INTEGER(args[1]);
    if (argCount >= 3 && IS_INTEGER(args[2])) length = (long)AS_INTEGER(args[2]);
    FILE* f = owl_fopen(AS_CSTRING(args[0]), "rb");
    if (f == NULL) { file_error("fChargeBuffer", AS_CSTRING(args[0])); return OBJ_VAL(obj_buffer_empty(0)); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (offset < 0 || offset > sz) { fclose(f); return OBJ_VAL(obj_buffer_empty(0)); }
    long remaining = sz - offset;
    long toRead = (length < 0 || length > remaining) ? remaining : length;
    fseek(f, offset, SEEK_SET);
    if (toRead <= 0 || toRead > INT_MAX) { fclose(f); owl_clear_error(); return OBJ_VAL(obj_buffer_empty(0)); }
    unsigned char* buf = (unsigned char*)malloc((size_t)toRead);
    size_t n = fread(buf, 1, (size_t)toRead, f);
    fclose(f);
    ObjBuffer* out = obj_new_buffer(buf, (int)n);
    free(buf);
    owl_clear_error();
    return OBJ_VAL(out);
}

/* fSauveBuffer(path, buffer) — overwrite file with buffer. */
static Value fn_fsave_buffer(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return BOOL_VAL(false);
    const void* data = NULL; int len = 0;
    if (IS_BUFFER(args[1])) {
        ObjBuffer* b = AS_BUFFER(args[1]); data = b->bytes; len = b->length;
    } else if (IS_STRING(args[1])) {
        ObjString* s = AS_STRING(args[1]); data = s->chars; len = s->length;
    } else {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "fSauveBuffer",
                              "native", "fSauveBuffer",
                              "arg", "2",
                              "expected", "buffer ou chaîne",
                              "actual", "autre type",
                              NULL);
        return BOOL_VAL(false);
    }
    FILE* f = owl_fopen(AS_CSTRING(args[0]), "wb");
    if (f == NULL) { file_error("fSauveBuffer", AS_CSTRING(args[0])); return BOOL_VAL(false); }
    size_t n = fwrite(data, 1, (size_t)len, f);
    fclose(f);
    if (n != (size_t)len) { file_error("fSauveBuffer (ecriture partielle)", AS_CSTRING(args[0])); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fCherche(handle, motif) — find a string motif in the file starting from
 * the current position. Returns the position of the first occurrence or -1.
 * Leaves the file cursor AT the match (or at EOF if not found). */
static Value fn_fsearch(int argCount, Value* args) {
    (void)argCount;
    int handle = extract_file_handle(args[0]);
    int slot = handle - 1;
    if (slot < 0 || slot >= MAX_OPEN_FILES || !fileSlotUsed[slot]) return INTEGER_VAL(-1);
    const char* patData = NULL;
    int patLen = 0;
    if (IS_STRING(args[1])) {
        ObjString* s = AS_STRING(args[1]);
        patData = s->chars; patLen = s->length;
    } else if (IS_BUFFER(args[1])) {
        ObjBuffer* b = AS_BUFFER(args[1]);
        patData = (const char*)b->bytes; patLen = b->length;
    } else {
        return INTEGER_VAL(-1);
    }
    if (patLen == 0) return INTEGER_VAL(-1);
    FILE* f = openFiles[slot];
    long start = ftell(f);
    char buf[8192];
    long pos = start;
    /* Naive: sliding window with overlap of patLen - 1. */
    int overlap = patLen - 1;
    int retained = 0;
    char windowBuf[16384];
    while (1) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n == 0) break;
        if (retained + (int)n > (int)sizeof(windowBuf)) break; /* too big for this naive impl */
        memcpy(windowBuf + retained, buf, n);
        int total = retained + (int)n;
        for (int i = 0; i <= total - patLen; i++) {
            if (memcmp(windowBuf + i, patData, (size_t)patLen) == 0) {
                long absPos = pos + (i - retained);
                fseek(f, absPos, SEEK_SET);
                return INTEGER_VAL((int64_t)absPos);
            }
        }
        pos += n;
        /* Keep last overlap bytes. */
        if (total > overlap) {
            memmove(windowBuf, windowBuf + total - overlap, (size_t)overlap);
            retained = overlap;
        } else {
            retained = total;
        }
    }
    return INTEGER_VAL(-1);
}

/* ================================================================
 * METADATA (fTaille, fDate, fHeure, fDateHeure)
 * ================================================================ */

/* fTaille(path | handle | FichierDisque) — doc 3036053.
 * Forme chaîne : stat(path) → taille en octets.
 * Forme handle/FichierDisque : taille du fichier ouvert (via ftell+fseek). */
static Value fn_fsize_path(int argCount, Value* args) {
    (void)argCount;
    /* Délégation forme handle/FichierDisque. */
    if (!IS_STRING(args[0])) {
        return fn_ftaille_open(argCount, args);
    }
    struct stat st;
    if (owl_stat(AS_CSTRING(args[0]), &st) != 0) {
        file_error("fTaille", AS_CSTRING(args[0]));
        return INTEGER_VAL(-1);
    }
    owl_clear_error();
    return INTEGER_VAL((int64_t)st.st_size);
}

/* Return a "YYYYMMDD" / "HHMMSS" / "YYYYMMDDHHMMSS" string from st.st_mtime. */
/* fDate/fHeure/fDateHeure selector constants (doc 3036019).
 * Valeur arbitraire OWL — identité du mode seule compte. */
#define FD_MODIFICATION 0
#define FD_CREATION     1
#define FD_ACCES        2

/* Extract timestamp from stat per selector. Defaults to mtime on Windows
 * where birthtime isn't always reliable via stat(). */
static time_t fdate_pick_time(const struct stat* st, int which) {
    switch (which) {
        case FD_CREATION: return st->st_ctime;
        case FD_ACCES:    return st->st_atime;
        case FD_MODIFICATION:
        default:          return st->st_mtime;
    }
}

/* Reads the optional 3rd selector arg (fModification/fCréation/fAccès). */
static int fdate_which_arg(int argCount, Value* args) {
    if (argCount >= 3 && IS_INTEGER(args[2])) return (int)AS_INTEGER(args[2]);
    return FD_MODIFICATION;
}

/* fDate(path [, nouvelleDate [, which]]) — doc 3036019.
 * Forme getter: args[1] == "" ou absent → retourne la date (AAAAMMJJ).
 * Forme setter: args[1] non vide → positionne la date (non implémenté: wip). */
static Value fn_fdate(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    struct stat st;
    if (owl_stat(AS_CSTRING(args[0]), &st) != 0) return OBJ_VAL(obj_copy_string("", 0));
    time_t ts = fdate_pick_time(&st, fdate_which_arg(argCount, args));
    struct tm* t = localtime(&ts);
    char buf[32];
    snprintf(buf, sizeof(buf), "%04d%02d%02d",
             (t->tm_year + 1900) % 10000,
             (t->tm_mon + 1) & 0xFF,
             t->tm_mday & 0xFF);
    return OBJ_VAL(obj_copy_string(buf, (int)strlen(buf)));
}

static Value fn_fheure(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    struct stat st;
    if (owl_stat(AS_CSTRING(args[0]), &st) != 0) return OBJ_VAL(obj_copy_string("", 0));
    time_t ts = fdate_pick_time(&st, fdate_which_arg(argCount, args));
    struct tm* t = localtime(&ts);
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d%02d%02d",
             t->tm_hour & 0xFF, t->tm_min & 0xFF, t->tm_sec & 0xFF);
    return OBJ_VAL(obj_copy_string(buf, (int)strlen(buf)));
}

static Value fn_fdateheure(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    struct stat st;
    if (owl_stat(AS_CSTRING(args[0]), &st) != 0) return OBJ_VAL(obj_copy_string("", 0));
    time_t ts = fdate_pick_time(&st, fdate_which_arg(argCount, args));
    struct tm* t = localtime(&ts);
    char buf[64];
    snprintf(buf, sizeof(buf), "%04d%02d%02d%02d%02d%02d",
             (t->tm_year + 1900) % 10000,
             (t->tm_mon + 1) & 0xFF,
             t->tm_mday & 0xFF,
             t->tm_hour & 0xFF,
             t->tm_min & 0xFF,
             t->tm_sec & 0xFF);
    return OBJ_VAL(obj_copy_string(buf, (int)strlen(buf)));
}

/* ================================================================
 * PATH HELPERS (fConstruitChemin, fRelativise, fChangeExtension, fSep,
 * fNomFichier, fFichierTemp, fRepParent)
 * ================================================================ */

/* Cibles de normalisation pour fSéparateur (<Séparateur> entier). */
#define OWL_SEP_PLATFORM 0
#define OWL_SEP_UNIX     1
#define OWL_SEP_WINDOWS  2

/* Modes de fRelativise. */
#define OWL_REL_ALL          0
#define OWL_REL_SUBDIR_ONLY  1

/* fSéparateur(<chemin> [, <séparateur>]) — uniformise les séparateurs d'un
 * chemin. <séparateur> peut être une des constantes fSéparateurPlateforme /
 * fSéparateurUnix / fSéparateurWindows, ou une chaîne arbitraire qui remplace
 * alors chaque séparateur. Sans argument, cible le séparateur de la plateforme. */
static Value fn_fseparateur(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    ObjString* src = AS_STRING(args[0]);

    /* Chaîne de remplacement : 1 char issu d'une constante, ou chaîne brute. */
    const char* repl = NULL;
    int repl_len = 0;
    char onechar[2];
    if (argCount >= 2 && IS_STRING(args[1])) {
        repl = AS_CSTRING(args[1]);
        repl_len = AS_STRING(args[1])->length;
    } else {
        char c = PATH_SEP_CHAR; /* fSéparateurPlateforme (et défaut) */
        if (argCount >= 2 && IS_INTEGER(args[1])) {
            long mode = (long)AS_INTEGER(args[1]);
            if (mode == OWL_SEP_UNIX) c = '/';
            else if (mode == OWL_SEP_WINDOWS) c = '\\';
        }
        onechar[0] = c; onechar[1] = '\0';
        repl = onechar; repl_len = 1;
    }

    /* Compte les séparateurs pour dimensionner la sortie. */
    int sepcount = 0;
    for (int i = 0; i < src->length; i++) if (is_path_sep(src->chars[i])) sepcount++;
    int out_len = src->length - sepcount + sepcount * repl_len;
    char* out = ALLOCATE(char, out_len + 1);
    int n = 0;
    for (int i = 0; i < src->length; i++) {
        if (is_path_sep(src->chars[i])) {
            memcpy(out + n, repl, (size_t)repl_len);
            n += repl_len;
        } else {
            out[n++] = src->chars[i];
        }
    }
    Value result = OBJ_VAL(obj_copy_string(out, n));
    FREE_ARRAY(char, out, out_len + 1);
    return result;
}

/* Un segment de chemin (vue sans copie). */
typedef struct { const char* s; int len; } OwlPathSeg;

/* Découpe un chemin en racine + segments. root reçoit "/" (absolu POSIX),
 * "x:" (lettre de lecteur, minuscule) ou "" (relatif). Retourne le nombre de
 * segments non vides. */
static int owl_path_split(const char* p, int plen, char* root, int rootcap,
                          OwlPathSeg* segs, int maxsegs) {
    int i = 0;
    root[0] = '\0';
    if (plen >= 1 && is_path_sep(p[0])) {
        if (rootcap > 1) { root[0] = '/'; root[1] = '\0'; }
        i = 1;
    } else if (plen >= 2 && p[1] == ':') {
        if (rootcap > 2) {
            root[0] = (char)tolower((unsigned char)p[0]);
            root[1] = ':'; root[2] = '\0';
        }
        i = 2;
    }
    int count = 0;
    while (i < plen && count < maxsegs) {
        while (i < plen && is_path_sep(p[i])) i++;
        if (i >= plen) break;
        int start = i;
        while (i < plen && !is_path_sep(p[i])) i++;
        segs[count].s = p + start;
        segs[count].len = i - start;
        count++;
    }
    return count;
}

/* Égalité de segments : insensible à la casse sous Windows (système de
 * fichiers insensible), sensible ailleurs. */
static bool owl_seg_eq(OwlPathSeg a, OwlPathSeg b) {
    if (a.len != b.len) return false;
#ifdef _WIN32
    for (int i = 0; i < a.len; i++)
        if (tolower((unsigned char)a.s[i]) != tolower((unsigned char)b.s[i])) return false;
    return true;
#else
    return memcmp(a.s, b.s, (size_t)a.len) == 0;
#endif
}

/* fRelativise(<chemin>, <référence> [, <mode>]) — chemin relatif du fichier
 * vis-à-vis du répertoire de référence. Calcul pur, aucun accès disque. Si le
 * chemin relatif ne peut pas être construit (racines/disques différents, ou
 * fichier hors référence en mode frelSousRépertoireUniquement), renvoie le
 * chemin d'origine du fichier inchangé. Séparateurs de sortie = plateforme. */
static Value fn_frelativise(int argCount, Value* args) {
    if (!IS_STRING(args[0]) || !IS_STRING(args[1]))
        return OBJ_VAL(obj_copy_string("", 0));
    ObjString* fileS = AS_STRING(args[0]);
    ObjString* refS  = AS_STRING(args[1]);
    bool subdirOnly = (argCount >= 3 && IS_INTEGER(args[2]) &&
                       (long)AS_INTEGER(args[2]) == OWL_REL_SUBDIR_ONLY);

    char froot[8], rroot[8];
    OwlPathSeg fsegs[64], rsegs[64];
    int fn = owl_path_split(fileS->chars, fileS->length, froot, sizeof froot, fsegs, 64);
    int rn = owl_path_split(refS->chars,  refS->length,  rroot, sizeof rroot, rsegs, 64);

    /* Racines (disque / absolu) différentes : pas de relatif possible. */
    if (strcmp(froot, rroot) != 0)
        return OBJ_VAL(obj_copy_string(fileS->chars, fileS->length));

    int maxc = fn < rn ? fn : rn;
    int common = 0;
    while (common < maxc && owl_seg_eq(fsegs[common], rsegs[common])) common++;
    int up = rn - common; /* niveaux à remonter depuis la référence */

    if (subdirOnly && up > 0)
        return OBJ_VAL(obj_copy_string(fileS->chars, fileS->length));

    char out[1024];
    int n = 0;
    char sep = PATH_SEP_CHAR;
    if (up == 0) {
        if (n < (int)sizeof(out) - 2) { out[n++] = '.'; out[n++] = sep; }
    } else {
        for (int k = 0; k < up && n < (int)sizeof(out) - 3; k++) {
            out[n++] = '.'; out[n++] = '.'; out[n++] = sep;
        }
    }
    for (int k = common; k < fn; k++) {
        int l = fsegs[k].len;
        if (n + l >= (int)sizeof(out) - 1) l = (int)sizeof(out) - 1 - n;
        memcpy(out + n, fsegs[k].s, (size_t)l);
        n += l;
        if (k < fn - 1 && n < (int)sizeof(out) - 1) out[n++] = sep;
    }
    /* "./" seul (fichier == référence) ou "../" final → retire le séparateur. */
    if (n > 1 && out[n - 1] == sep) n--;
    return OBJ_VAL(obj_copy_string(out, n));
}

/* fSep() -> platform path separator as a 1-char string. */
static Value fn_fsep(int argCount, Value* args) {
    (void)argCount; (void)args;
    char s[2] = { PATH_SEP_CHAR, 0 };
    return OBJ_VAL(obj_copy_string(s, 1));
}

/* fConstruitChemin(<dir>, <file> [, <extension>]) — doc 1000019880.
 * Algorithm: CompléteRep(<dir>) + <file> + ["." if ext lacks leading dot] + <ext>.
 * Arity 2 = dir + file. Arity 3 = dir + file + ext (smart dot). */
/* CompléteRep(chemin) — doc 3024018.
 * Ajoute le séparateur de répertoire (`\\` Windows, `/` Unix) à la fin du
 * chemin si absent. Trim les espaces avant/après. Chaîne vide → "". */
Value owl_complete_rep(Value v) {
    if (!IS_STRING(v)) return OBJ_VAL(obj_copy_string("", 0));
    ObjString* s = AS_STRING(v);
    int start = 0, end = s->length;
    /* Trim spaces (SansEspace canon) */
    while (start < end && (s->chars[start] == ' ' || s->chars[start] == '\t')) start++;
    while (end > start && (s->chars[end-1] == ' ' || s->chars[end-1] == '\t')) end--;
    int len = end - start;
    if (len == 0) return OBJ_VAL(obj_copy_string("", 0));
    /* Already terminated by a separator? */
    char last = s->chars[end - 1];
    if (last == '/' || last == '\\') {
        return OBJ_VAL(obj_copy_string(s->chars + start, len));
    }
    /* Append platform separator */
    char buf[1024];
    if (len + 1 >= (int)sizeof(buf)) len = (int)sizeof(buf) - 2;
    memcpy(buf, s->chars + start, (size_t)len);
    buf[len] = PATH_SEP_CHAR;
    return OBJ_VAL(obj_copy_string(buf, len + 1));
}

static Value fn_complete_rep(int argCount, Value* args) {
    (void)argCount;
    return owl_complete_rep(args[0]);
}

static Value fn_fbuild_path(int argCount, Value* args) {
    char out[1024];
    int n = 0;
    /* <dir> */
    if (argCount >= 1 && IS_STRING(args[0])) {
        ObjString* dir = AS_STRING(args[0]);
        int dl = dir->length;
        if (dl > (int)sizeof(out) - 1) dl = (int)sizeof(out) - 1;
        memcpy(out, dir->chars, (size_t)dl);
        n = dl;
        /* Add separator if dir non-empty and doesn't end with one */
        if (n > 0 && !is_path_sep(out[n - 1]) && n < (int)sizeof(out) - 1) {
            out[n++] = PATH_SEP_CHAR;
        }
    }
    /* <file> */
    if (argCount >= 2 && IS_STRING(args[1])) {
        ObjString* file = AS_STRING(args[1]);
        const char* fp = file->chars;
        int fl = file->length;
        /* Skip leading separator on file part */
        if (fl > 0 && is_path_sep(fp[0])) { fp++; fl--; }
        if (n + fl > (int)sizeof(out) - 1) fl = (int)sizeof(out) - 1 - n;
        memcpy(out + n, fp, (size_t)fl);
        n += fl;
    }
    /* <extension> (optionnel): préfixe "." si absent */
    if (argCount >= 3 && IS_STRING(args[2])) {
        ObjString* ext = AS_STRING(args[2]);
        if (ext->length > 0) {
            if (ext->chars[0] != '.' && n < (int)sizeof(out) - 1) {
                out[n++] = '.';
            }
            int el = ext->length;
            if (n + el > (int)sizeof(out) - 1) el = (int)sizeof(out) - 1 - n;
            memcpy(out + n, ext->chars, (size_t)el);
            n += el;
        }
    }
    return OBJ_VAL(obj_copy_string(out, n));
}

/* fChangeExtension(path, newExt) — swap the extension (newExt with or
 * without leading dot). */
static Value fn_fchange_ext(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return OBJ_VAL(obj_copy_string("", 0));
    ObjString* src = AS_STRING(args[0]);
    ObjString* ext = AS_STRING(args[1]);
    int dot = -1;
    for (int i = src->length - 1; i >= 0; i--) {
        if (src->chars[i] == '.') { dot = i; break; }
        if (is_path_sep(src->chars[i])) break;
    }
    int base = dot >= 0 ? dot : src->length;
    char buf[1024];
    int n = base < (int)sizeof(buf) - 1 ? base : (int)sizeof(buf) - 1;
    memcpy(buf, src->chars, (size_t)n);
    const char* e = ext->chars;
    int elen = ext->length;
    if (elen > 0 && e[0] != '.' && n < (int)sizeof(buf) - 1) {
        buf[n++] = '.';
    }
    if (n + elen > (int)sizeof(buf) - 1) elen = (int)sizeof(buf) - 1 - n;
    memcpy(buf + n, e, (size_t)elen);
    n += elen;
    return OBJ_VAL(obj_copy_string(buf, n));
}

/* fNomFichier(path) — basename (alias for fExtraitChemin+NomEtExtension). */
/* fNomFichier(arg) — doc 1000017290.
 * - arg int/FichierDisque : retourne le chemin complet du fichier ouvert
 * - arg string            : retourne le basename (extension OWL pratique) */
static Value fn_fbasename(int argCount, Value* args) {
    (void)argCount;
    /* Si c'est un handle de fichier ouvert (entier ou FichierDisque),
     * déléguer à fn_fnom_fichier qui retourne le path complet. */
    if (IS_INTEGER(args[0]) || IS_REAL(args[0]) || IS_INSTANCE(args[0])) {
        return fn_fnom_fichier(argCount, args);
    }
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    ObjString* src = AS_STRING(args[0]);
    int sep = -1;
    for (int i = 0; i < src->length; i++) {
        if (is_path_sep(src->chars[i])) sep = i;
    }
    int start = sep + 1;
    return OBJ_VAL(obj_copy_string(src->chars + start, src->length - start));
}

/* fRepParent(path) — parent directory. */
static Value fn_fparent(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    ObjString* src = AS_STRING(args[0]);
    int sep = -1;
    for (int i = src->length - 1; i >= 0; i--) {
        if (is_path_sep(src->chars[i])) { sep = i; break; }
    }
    if (sep < 0) return OBJ_VAL(obj_copy_string("", 0));
    /* Keep the drive letter + separator on Windows (e.g. "C:/"). */
    int keepLen = sep;
    if (keepLen == 0 || (keepLen == 2 && src->chars[1] == ':')) keepLen = sep + 1;
    return OBJ_VAL(obj_copy_string(src->chars, keepLen));
}

/* fFichierTemp([prefix [, dir]]) — unique temp filename. Doc 3036044.
 * Produit un chemin mais ne crée pas le fichier.
 *   prefix : préfixe du nom (par défaut "owl")
 *   dir    : répertoire (par défaut: TEMP / TMPDIR / /tmp) */
static Value fn_ftempname(int argCount, Value* args) {
    const char* prefix = "owl";
    const char* dir = NULL;
    if (argCount >= 1 && IS_STRING(args[0])) prefix = AS_CSTRING(args[0]);
    if (argCount >= 2 && IS_STRING(args[1])) dir = AS_CSTRING(args[1]);
    if (dir == NULL || *dir == '\0') {
        dir = owl_getenv("TEMP");
        if (dir == NULL) dir = owl_getenv("TMPDIR");
        if (dir == NULL) dir = "/tmp";
    }
    char out[1024];
    static int counter = 0;
    counter++;
    /* Strip trailing separator from dir to avoid duplicates */
    int dirLen = (int)strlen(dir);
    while (dirLen > 0 && (dir[dirLen-1] == '/' || dir[dirLen-1] == '\\')) dirLen--;
    snprintf(out, sizeof(out), "%.*s%c%s_%llx_%d.tmp",
             dirLen, dir, PATH_SEP_CHAR, prefix,
             (unsigned long long)time(NULL), counter);
    return OBJ_VAL(obj_copy_string(out, (int)strlen(out)));
}

/* ================================================================
 * DIRECTORY UTILITIES (fCompare, fRepTaille, fRepCopie, fListeFichier
 * recursive)
 * ================================================================ */

/* fCompare(path1, path2) — byte-for-byte compare. Returns 0 if identical,
 * -1 if different, -2 on error (couldn't open). */
/* fCompare(path1, path2) — doc 3036002. Retour:
 *   0  = fichiers identiques (ou chemins identiques)
 *   1  = fichiers différents
 *   -1 = <path1> introuvable
 *   -2 = <path2> introuvable */
static Value fn_fcompare(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return INTEGER_VAL(-1);
    FILE* a = owl_fopen(AS_CSTRING(args[0]), "rb");
    if (a == NULL) { file_error("fCompare (source 1)", AS_CSTRING(args[0])); return INTEGER_VAL(-1); }
    FILE* b = owl_fopen(AS_CSTRING(args[1]), "rb");
    if (b == NULL) { file_error("fCompare (source 2)", AS_CSTRING(args[1])); fclose(a); return INTEGER_VAL(-2); }
    char buf1[4096], buf2[4096];
    int diff = 0;
    while (1) {
        size_t n1 = fread(buf1, 1, sizeof(buf1), a);
        size_t n2 = fread(buf2, 1, sizeof(buf2), b);
        if (n1 != n2) { diff = 1; break; }
        if (n1 == 0) break;
        if (memcmp(buf1, buf2, n1) != 0) { diff = 1; break; }
    }
    fclose(a); fclose(b);
    owl_clear_error();
    return INTEGER_VAL(diff);
}

/* fRepTaille(path) — total size of a directory tree in bytes. */
static int64_t dir_size_recursive(const char* path) {
    OwlDir* d = owl_opendir(path);
    if (d == NULL) return 0;
    int64_t total = 0;
    const char* name;
    char child[1024];
    while ((name = owl_readdir(d)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        snprintf(child, sizeof(child), "%s/%s", path, name);
        struct stat st;
        if (owl_stat(child, &st) == 0) {
            if ((st.st_mode & S_IFMT) == S_IFDIR) total += dir_size_recursive(child);
            else total += (int64_t)st.st_size;
        }
    }
    owl_closedir(d);
    return total;
}

static Value fn_frepsize(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0])) return INTEGER_VAL(0);
    return INTEGER_VAL(dir_size_recursive(AS_CSTRING(args[0])));
}

/* fRepCopie(src, dst) — recursive directory copy. Creates dst if needed. */
static bool copy_file_single(const char* src, const char* dst) {
    FILE* in = owl_fopen(src, "rb");
    if (in == NULL) return false;
    FILE* out = owl_fopen(dst, "wb");
    if (out == NULL) { fclose(in); return false; }
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { fclose(in); fclose(out); return false; }
    }
    fclose(in); fclose(out);
    return true;
}

static bool copy_dir_recursive(const char* src, const char* dst) {
    struct stat st;
    if (owl_stat(dst, &st) != 0) {
        if (owl_mkdir_one(dst) != 0 && errno != EEXIST) return false;
    }
    OwlDir* d = owl_opendir(src);
    if (d == NULL) return false;
    const char* name;
    char childSrc[1024], childDst[1024];
    bool ok = true;
    while ((name = owl_readdir(d)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        snprintf(childSrc, sizeof(childSrc), "%s/%s", src, name);
        snprintf(childDst, sizeof(childDst), "%s/%s", dst, name);
        struct stat cst;
        if (owl_stat(childSrc, &cst) == 0) {
            if ((cst.st_mode & S_IFMT) == S_IFDIR) {
                if (!copy_dir_recursive(childSrc, childDst)) ok = false;
            } else {
                if (!copy_file_single(childSrc, childDst)) ok = false;
            }
        }
    }
    owl_closedir(d);
    return ok;
}

static Value fn_frepcopy(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    bool ok = copy_dir_recursive(AS_CSTRING(args[0]), AS_CSTRING(args[1]));
    if (!ok) { file_error("fRepCopie", AS_CSTRING(args[0])); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* Déplace une entrée (fichier ou dossier) de src vers dst. Tente un rename
 * atomique (même système de fichiers), avec repli copie+suppression pour le
 * cas cross-device. */
static bool move_entry(const char* src, const char* dst, bool isDir) {
    if (owl_rename(src, dst) == 0) return true;
    if (isDir) {
        if (!copy_dir_recursive(src, dst)) return false;
        return rmdir_recursive(src);
    }
    if (!copy_file_single(src, dst)) return false;
    return owl_remove(src) == 0;
}

/* fRépertoireDéplace(source, dest [, flags]) / fMoveDirectory.
 * Déplace le CONTENU d'un dossier vers une destination.
 *  - source avec masque (* / ?) sur le dernier segment : seules les entrées
 *    dont le nom correspond au masque sont déplacées, le reste reste en place.
 *  - source sans masque : tout le contenu du dossier est déplacé.
 *  - frRécursif requis pour déplacer effectivement : si le dossier contient
 *    des éléments à déplacer et que le flag est absent, rien ne bouge (canon).
 *  - retourne Vrai en cas de succès. */
static Value fn_dir_move(int argCount, Value* args) {
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    const char* srcRaw = AS_CSTRING(args[0]);
    const char* dstRaw = AS_CSTRING(args[1]);
    int flags = 0;
    if (argCount >= 3 && IS_INTEGER(args[2])) flags = (int)AS_INTEGER(args[2]);
    bool recursive = (flags & FR_RECURSIF) != 0;

    /* Décompose la source en dossier + masque éventuel (dernier segment). */
    char srcDir[1024];
    char pattern[256];
    bool hasPattern = false;
    if (path_has_wildcard(srcRaw)) {
        const char* lastSep = NULL;
        for (const char* p = srcRaw; *p; p++) if (is_path_sep(*p)) lastSep = p;
        if (lastSep == NULL) {
            snprintf(srcDir, sizeof(srcDir), ".");
            snprintf(pattern, sizeof(pattern), "%s", srcRaw);
        } else {
            int dl = (int)(lastSep - srcRaw);
            if (dl == 0) { srcDir[0] = PATH_SEP_CHAR; srcDir[1] = '\0'; }
            else {
                if (dl >= (int)sizeof(srcDir)) dl = (int)sizeof(srcDir) - 1;
                memcpy(srcDir, srcRaw, (size_t)dl); srcDir[dl] = '\0';
            }
            snprintf(pattern, sizeof(pattern), "%s", lastSep + 1);
        }
        hasPattern = true;
    } else {
        int dl = (int)strlen(srcRaw);
        if (dl >= (int)sizeof(srcDir)) dl = (int)sizeof(srcDir) - 1;
        memcpy(srcDir, srcRaw, (size_t)dl); srcDir[dl] = '\0';
        while (dl > 1 && is_path_sep(srcDir[dl - 1])) srcDir[--dl] = '\0';
    }

    /* Normalise la destination (sans séparateur final superflu). */
    char dstDir[1024];
    int ddl = (int)strlen(dstRaw);
    if (ddl >= (int)sizeof(dstDir)) ddl = (int)sizeof(dstDir) - 1;
    memcpy(dstDir, dstRaw, (size_t)ddl); dstDir[ddl] = '\0';
    while (ddl > 1 && is_path_sep(dstDir[ddl - 1])) dstDir[--ddl] = '\0';

    /* Collecte des noms à déplacer (une passe, avant toute mutation :
     * déplacer pendant l'itération du répertoire n'est pas portable). */
    OwlDir* d = owl_opendir(srcDir);
    if (d == NULL) { file_error("fRépertoireDéplace", srcDir); return BOOL_VAL(false); }
    char** names = NULL;
    int nc = 0, ncap = 0;
    const char* name;
    while ((name = owl_readdir(d)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (hasPattern && !glob_match(name, pattern)) continue;
        if (nc == ncap) {
            ncap = ncap ? ncap * 2 : 8;
            names = (char**)realloc(names, (size_t)ncap * sizeof(char*));
        }
        names[nc++] = safe_strdup(name);
    }
    owl_closedir(d);

    /* Garde frRécursif : du contenu à déplacer mais pas de flag → rien ne bouge. */
    if (nc > 0 && !recursive) {
        for (int i = 0; i < nc; i++) free(names[i]);
        free(names);
        return BOOL_VAL(false);
    }

    /* Crée la destination si elle n'existe pas encore. */
    struct stat dst_st;
    if (owl_stat(dstDir, &dst_st) != 0) {
        if (owl_mkdir_one(dstDir) != 0 && errno != EEXIST) {
            file_error("fRépertoireDéplace (destination)", dstDir);
            for (int i = 0; i < nc; i++) free(names[i]);
            free(names);
            return BOOL_VAL(false);
        }
    }

    bool ok = true;
    for (int i = 0; i < nc; i++) {
        char from[1024], to[1024];
        snprintf(from, sizeof(from), "%s%c%s", srcDir, PATH_SEP_CHAR, names[i]);
        snprintf(to, sizeof(to), "%s%c%s", dstDir, PATH_SEP_CHAR, names[i]);
        struct stat st;
        bool isDir = owl_stat(from, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
        if (!move_entry(from, to, isDir)) ok = false;
        free(names[i]);
    }
    free(names);

    if (!ok) { file_error("fRépertoireDéplace", srcRaw); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fDéplaceFichier(source, dest) / fMoveFile — déplace un fichier.
 *  - source avec masque (* / ?) sur le dernier segment : tous les FICHIERS
 *    du dossier dont le nom correspond au masque sont déplacés vers dest
 *    (un dossier, créé au besoin). Les entrées non matchantes et les
 *    sous-dossiers restent en place (symétrie fCopieFichier).
 *  - source sans masque : déplace/renomme un fichier unique (rename
 *    atomique, repli copie+suppression cross-device).
 *  - retourne Vrai en cas de succès. */
static Value fn_file_move(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    const char* srcRaw = AS_CSTRING(args[0]);
    const char* dstRaw = AS_CSTRING(args[1]);

    if (!path_has_wildcard(srcRaw)) {
        /* Fichier unique : rename atomique, repli copie+suppression cross-device. */
        if (!move_entry(srcRaw, dstRaw, false)) {
            file_error("fDéplaceFichier", srcRaw);
            return BOOL_VAL(false);
        }
        owl_clear_error();
        return BOOL_VAL(true);
    }

    /* Décompose la source en dossier + masque (dernier segment). */
    const char* lastSep = NULL;
    for (const char* p = srcRaw; *p; p++) if (is_path_sep(*p)) lastSep = p;
    char srcDir[1024];
    char pattern[256];
    if (lastSep == NULL) {
        snprintf(srcDir, sizeof(srcDir), ".");
        snprintf(pattern, sizeof(pattern), "%s", srcRaw);
    } else {
        int dl = (int)(lastSep - srcRaw);
        if (dl == 0) { srcDir[0] = PATH_SEP_CHAR; srcDir[1] = '\0'; }
        else {
            if (dl >= (int)sizeof(srcDir)) dl = (int)sizeof(srcDir) - 1;
            memcpy(srcDir, srcRaw, (size_t)dl); srcDir[dl] = '\0';
        }
        snprintf(pattern, sizeof(pattern), "%s", lastSep + 1);
    }

    /* Normalise la destination (sans séparateur final superflu). */
    char dstDir[1024];
    int ddl = (int)strlen(dstRaw);
    if (ddl >= (int)sizeof(dstDir)) ddl = (int)sizeof(dstDir) - 1;
    memcpy(dstDir, dstRaw, (size_t)ddl); dstDir[ddl] = '\0';
    while (ddl > 1 && is_path_sep(dstDir[ddl - 1])) dstDir[--ddl] = '\0';

    /* Collecte des noms de FICHIERS matchant AVANT toute mutation (déplacer
     * pendant l'itération du répertoire n'est pas portable). Sous-dossiers
     * ignorés : fDéplaceFichier ne déplace que des fichiers. */
    OwlDir* d = owl_opendir(srcDir);
    if (d == NULL) { file_error("fDéplaceFichier", srcDir); return BOOL_VAL(false); }
    char** names = NULL;
    int nc = 0, ncap = 0;
    const char* name;
    while ((name = owl_readdir(d)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (!glob_match(name, pattern)) continue;
        char full[1024];
        snprintf(full, sizeof(full), "%s%c%s", srcDir, PATH_SEP_CHAR, name);
        struct stat st;
        if (owl_stat(full, &st) != 0) continue;
        if ((st.st_mode & S_IFMT) == S_IFDIR) continue;
        if (nc == ncap) {
            ncap = ncap ? ncap * 2 : 8;
            names = (char**)realloc(names, (size_t)ncap * sizeof(char*));
        }
        names[nc++] = safe_strdup(name);
    }
    owl_closedir(d);

    /* Crée la destination si elle n'existe pas encore. */
    struct stat dst_st;
    if (owl_stat(dstDir, &dst_st) != 0) {
        if (owl_mkdir_one(dstDir) != 0 && errno != EEXIST) {
            file_error("fDéplaceFichier (destination)", dstDir);
            for (int i = 0; i < nc; i++) free(names[i]);
            free(names);
            return BOOL_VAL(false);
        }
    }

    bool ok = true;
    for (int i = 0; i < nc; i++) {
        char from[1024], to[1024];
        snprintf(from, sizeof(from), "%s%c%s", srcDir, PATH_SEP_CHAR, names[i]);
        snprintf(to, sizeof(to), "%s%c%s", dstDir, PATH_SEP_CHAR, names[i]);
        if (!move_entry(from, to, false)) ok = false;
        free(names[i]);
    }
    free(names);

    if (!ok) { file_error("fDéplaceFichier (glob)", srcRaw); return BOOL_VAL(false); }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* fRépertoireRenomme(source, dest) / fRenameDirectory — renomme un répertoire.
 * Retourne Vrai en cas de succès. */
static Value fn_dir_rename(int argCount, Value* args) {
    (void)argCount;
    if (!IS_STRING(args[0]) || !IS_STRING(args[1])) return BOOL_VAL(false);
    if (owl_rename(AS_CSTRING(args[0]), AS_CSTRING(args[1])) != 0) {
        file_error("fRépertoireRenomme", AS_CSTRING(args[0]));
        return BOOL_VAL(false);
    }
    owl_clear_error();
    return BOOL_VAL(true);
}

/* SysVariableEnvironnement(nom [, defaut]) -> valeur exacte de la variable
 * d'environnement du système, "" (ou defaut) si absente.
 *
 * Divergence ASSUMEE par addition du canon WL SysEnvironnement (doc 3073014) :
 * ce dernier rend la ligne entière "NOM=VALEUR" avec un match PREFIXE générique
 * (SysEnvironnement("PR") -> "PROMPT=..."), un footgun. Ici : match EXACT sur le
 * nom (owl_getenv == _wgetenv/getenv, exact par nature) et retour de la VALEUR
 * seule, sémantique os.getenv / process.env. L'écriture d'env reste hors-scope. */
static Value fn_sys_env_var(int argCount, Value* args) {
    if (!IS_STRING(args[0])) return OBJ_VAL(obj_copy_string("", 0));
    const char* val = owl_getenv(AS_CSTRING(args[0]));
    if (val == NULL) {
        /* Absente : défaut fourni (chaîne) tel quel, sinon chaîne vide. */
        if (argCount >= 2 && IS_STRING(args[1])) return args[1];
        return OBJ_VAL(obj_copy_string("", 0));
    }
    return OBJ_VAL(obj_copy_string(val, (int)strlen(val)));
}

/* ================================================================
 * REGISTRATION
 * ================================================================ */

/* ================================================================
 * Registry declarations — Fichiers family (fXxx).
 * File function names don't use accents (fEcrit, fLit, fCree…).
 * ================================================================ */

static const OwlParam p_path[]     = { {"chemin", "chaîne", "chemin de fichier"}, {0} };
static const OwlParam p_path_mode[]= { {"chemin", "chaîne", "chemin"}, {"mode", "entier", "foLecture/foEcriture/…"}, {0} };
static const OwlParam p_fid_c[]    = { {"id", "entier", "identifiant"}, {"contenu", "chaîne|buffer", "à écrire"}, {0} };
static const OwlParam p_pc[]       = { {"chemin", "chaîne", "fichier"}, {"contenu", "chaîne", "texte"}, {0} };
static const OwlParam p_pb[]       = { {"chemin", "chaîne", "fichier"}, {"buffer", "buffer", "données"}, {0} };
static const OwlParam p_pp[]       = { {"source", "chaîne", "source"}, {"dest", "chaîne", "destination"}, {0} };
static const OwlParam p_fsep[]     = { {"chemin", "chaîne", "chemin à normaliser"},
                                        {"séparateur", "chaîne|entier?",
                                         "cible : fSéparateurPlateforme (défaut), fSéparateurUnix, "
                                         "fSéparateurWindows, ou une chaîne de remplacement"}, {0} };
static const OwlSignature sig_fsep_norm[] = { {1, p_fsep, "chaîne", "chemin aux séparateurs de la plateforme"},
                                               {2, p_fsep, "chaîne", "chemin aux séparateurs de la cible"}, {0} };
static const OwlParam p_frel[]     = { {"chemin", "chaîne", "chemin complet du fichier"},
                                        {"référence", "chaîne", "répertoire de référence"},
                                        {"mode", "entier?", "frelTout (défaut) ou frelSousRépertoireUniquement"}, {0} };
static const OwlSignature sig_frel[] = { {2, p_frel, "chaîne", "chemin relatif du fichier"},
                                          {3, p_frel, "chaîne", "chemin relatif selon le mode"}, {0} };
static const OwlParam p_path_mode2[] = {
    {"chemin",    "chaîne", "chemin"},
    {"composant", "entier", "composant à extraire", &E_fExtraitPartie},
    {0}
};

static const OwlSignature sig_path_bool[]  = { {1, p_path, "booléen", "Vrai/Faux"}, {0} };
static const OwlSignature sig_path_int[]   = { {1, p_path, "entier", "taille en octets"}, {0} };
static const OwlSignature sig_create[]      = { {1, p_path, "FichierDisque", "fichier créé et ouvert en lecture/écriture"}, {0} };
static const OwlParam p_load_text[]        = { {"chemin", "chaîne", "fichier à charger"},
                                                {"encodage", "owlEncodage", "encodage source du fichier (défaut encUTF8)", &E_owlEncodage},
                                                {0} };
static const OwlSignature sig_load_text[]  = { {1, p_path, "chaîne", "contenu (décodé en UTF-8 interne)"},
                                                {2, p_load_text, "chaîne", "contenu décodé depuis l'encodage indiqué"}, {0} };
static const OwlParam p_load_buf[]         = { {"chemin", "chaîne", "fichier à charger"},
                                                {"offset", "entier?", "position de départ (défaut 0)"},
                                                {"longueur", "entier?", "taille max à lire (défaut: tout)"},
                                                {0} };
static const OwlSignature sig_load_buf[]   = { {1, p_path, "buffer", "contenu entier"},
                                                {2, p_load_buf, "buffer", "contenu depuis offset"},
                                                {3, p_load_buf, "buffer", "contenu depuis offset (max length)"},
                                                {0} };
static const OwlSignature sig_open[]       = { {1, p_path, "FichierDisque", "fichier ouvert (mode par défaut foLectureEcriture)"},
                                                {2, p_path_mode, "FichierDisque", "fichier ouvert (mode combinable bit-à-bit)"}, {0} };
static const OwlParam p_save_text_enc[]    = { {"chemin", "chaîne", "fichier"},
                                                {"contenu", "chaîne", "texte"},
                                                {"encodage", "owlEncodage", "encodage cible avant écriture (défaut encUTF8)", &E_owlEncodage},
                                                {0} };
static const OwlSignature sig_save_text[]  = { {2, p_pc,   "booléen", "succès"},
                                                {3, p_save_text_enc, "booléen", "succès (avec encodage)"}, {0} };
static const OwlSignature sig_save_buf[]   = { {2, p_pb,   "booléen", "succès"}, {0} };
static const OwlSignature sig_insert_text[] = { {2, p_pc,  "booléen", "succès"}, {0} };
static const OwlSignature sig_copy[]       = { {2, p_pp,   "booléen", "succès"}, {0} };
static const OwlParam p_creelien[]         = { {"cible", "chaîne", "chemin du fichier existant vers lequel pointer"},
                                                {"lien",  "chaîne", "chemin du lien à créer"},
                                                {"type",  "entier", "fLienPhysique ou fLienSymbolique"}, {0} };
static const OwlSignature sig_creelien[]   = { {3, p_creelien, "booléen", "Vrai si le lien a été créé"}, {0} };
static const OwlParam p_copy_flags[]       = { {"source",      "chaîne", "fichier ou pattern avec * / ?"},
                                                {"destination", "chaîne", "fichier ou dossier"},
                                                {"flags",       "entier?", "combinaison fr* (frRécursif, …)"}, {0} };
static const OwlSignature sig_copy_flags[] = { {2, p_pp,         "booléen", "succès"},
                                                {3, p_copy_flags, "booléen", "succès"}, {0} };
static const OwlParam p_fsplit[]           = { {"fichier",       "chaîne",  "fichier à découper"},
                                                {"tailleMax",     "entier",  "taille maximale de chaque morceau en octets (> 0)"},
                                                {"fichierSortie", "chaîne?", "base des morceaux créés (défaut : fichier source)"},
                                                {"option",        "entier?", "fSupprimeSource pour supprimer le fichier source"}, {0} };
static const OwlSignature sig_fsplit[]     = { {2, p_fsplit, "entier", "nombre de morceaux créés, 0 en cas d'erreur"},
                                                {3, p_fsplit, "entier", "nombre de morceaux créés"},
                                                {4, p_fsplit, "entier", "nombre de morceaux créés"}, {0} };
static const OwlParam p_fmerge[]           = { {"fichier",       "chaîne",  "base des morceaux, sans l'extension .001"},
                                                {"fichierSortie", "chaîne?", "fichier reconstruit (défaut : base des morceaux)"},
                                                {"option",        "entier?", "fSupprimeDestination et/ou fSupprimeSource"}, {0} };
static const OwlSignature sig_fmerge[]     = { {1, p_fmerge, "entier", "nombre de morceaux regroupés, 0 en cas d'erreur"},
                                                {2, p_fmerge, "entier", "nombre de morceaux regroupés"},
                                                {3, p_fmerge, "entier", "nombre de morceaux regroupés"}, {0} };
static const OwlParam p_file_move[]        = { {"source",      "chaîne", "fichier, ou masque (* / ?) sur le dernier segment"},
                                                {"destination", "chaîne", "fichier cible, ou dossier (cas masque)"}, {0} };
static const OwlSignature sig_file_move[]   = { {2, p_file_move, "booléen", "succès"}, {0} };
static const OwlParam p_dir_move[]         = { {"source",      "chaîne", "dossier ou masque (* / ?) appliqué à son contenu"},
                                                {"destination", "chaîne", "dossier de destination"},
                                                {"options",     "entier?", "combinaison fr* (frRécursif requis pour déplacer un contenu)"}, {0} };
static const OwlSignature sig_dir_move[]    = { {2, p_pp,       "booléen", "succès"},
                                                {3, p_dir_move, "booléen", "succès"}, {0} };
static const OwlSignature sig_extract[]    = { {2, p_path_mode2, "chaîne", "composant extrait"}, {0} };
static const OwlParam p_content_type[]     = { {"chemin", "chaîne", "chemin du fichier (l'extension détermine le type)"}, {0} };
static const OwlSignature sig_content_type[] = { {1, p_content_type, "chaîne", "type MIME, ou application/octet-stream si inconnu"}, {0} };
static const OwlParam p_est_image[]        = { {"source", "chaîne|buffer", "chemin du fichier ou buffer à analyser"}, {0} };
static const OwlSignature sig_est_image[]  = { {1, p_est_image, "booléen", "Vrai si le contenu correspond à une image reconnue"}, {0} };
static const OwlSignature sig_dir_bool[]   = { {1, p_path, "booléen", "Vrai/Faux"}, {0} };
static const OwlSignature sig_dir_create[] = { {1, p_path, "booléen", "Vrai si créé ou déjà existant, sinon Faux"}, {0} };
static const OwlSignature sig_dir_void[]   = { {1, p_path, "rien", "opération effectuée"}, {0} };
static const OwlParam p_dir_rm[]           = { {"chemin", "chaîne", "dossier à supprimer"},
                                                {"indicateur", "entier?", "frRécursif pour supprimer le contenu"}, {0} };
static const OwlSignature sig_dir_rm[]      = { {1, p_path, "booléen", "succès"},
                                                {2, p_dir_rm, "booléen", "succès (avec indicateur)"}, {0} };
static const OwlParam p_dir_list[]         = { {"chemin", "chaîne", "dossier de départ"},
                                                {"options", "entier?", "combinaison fr* (frRécursif…)"}, {0} };
static const OwlParam p_dir_list_cb[]      = { {"chemin", "chaîne", "dossier de départ"},
                                                {"callback", "procédure", "appelée pour chaque sous-dossier"},
                                                {"pointeur", "entier?", "passé tel quel à la procédure"},
                                                {"options", "entier?", "combinaison fr*"}, {0} };
static const OwlSignature sig_dir_list[]   = { {1, p_path, "chaîne", "chemins CRLF-séparés"},
                                                {2, p_dir_list, "chaîne", "avec options"},
                                                {3, p_dir_list_cb, "entier", "forme callback"},
                                                {4, p_dir_list_cb, "entier", "forme callback complète"}, {0} };
static const OwlParam p_file_list[]        = { {"pattern", "chaîne", "chemin avec wildcard (*.bmp, dir/*.txt)"},
                                                {"options", "entier?", "combinaison fr*"}, {0} };
static const OwlParam p_file_list_cb[]     = { {"pattern", "chaîne", "chemin avec wildcard"},
                                                {"callback", "procédure", "appelée pour chaque fichier"},
                                                {"pointeur", "entier?", "passé tel quel à la procédure"},
                                                {"options", "entier?", "combinaison fr*"}, {0} };
static const OwlSignature sig_file_list[]  = { {1, p_file_list, "chaîne", "chemins CRLF-séparés"},
                                                {2, p_file_list, "chaîne", "avec options"},
                                                {3, p_file_list_cb, "entier", "forme callback"},
                                                {4, p_file_list_cb, "entier", "forme callback complète"}, {0} };
static const OwlSignature sig_no_arg[]     = { {0, NULL, "chaîne", "chemin"}, {0} };
static const OwlParam p_dir_set[]          = { {"chemin", "chaîne?", "nouveau dossier courant (optionnel)"}, {0} };
static const OwlSignature sig_cwd[]        = { {0, NULL,        "chaîne", "dossier courant"},
                                                {1, p_dir_set,   "chaîne", "change et retourne le nouveau"}, {0} };
static const OwlParam p_ftempname[]        = { {"prefixe",   "chaîne?", "préfixe du nom (défaut 'owl')"},
                                                {"repertoire","chaîne?", "dossier (défaut: dossier temp système)"},
                                                {0} };
static const OwlSignature sig_ftempname[]  = { {0, NULL, "chaîne", "chemin temporaire unique"},
                                                {1, p_ftempname, "chaîne", "avec préfixe"},
                                                {2, p_ftempname, "chaîne", "avec préfixe et dossier"}, {0} };
static const OwlParam p_trunc[]            = { {"id",     "entier", "identifiant fichier"},
                                                {"taille", "entier", "nouvelle taille en octets (tronque ou étend le fichier)"},
                                                {0} };
static const OwlSignature sig_trunc[]      = { {2, p_trunc, "rien", ""}, {0} };
static const OwlSignature sig_fsearch[]    = { {2, p_fid_c, "entier", "offset en octets (base 0) du début de l'occurrence, -1 si absente"}, {0} };
static const OwlParam p_fdate[]            = { {"chemin",       "chaîne", "fichier à inspecter"},
                                                {"nouvelleDate", "chaîne?", "date à positionner (\"\" pour getter)"},
                                                {"which",        "entier?", "fModification/fCréation/fAccès"},
                                                {0} };
static const OwlSignature sig_fdate[]      = { {1, p_path,  "date",  "date de modification"},
                                                {2, p_fdate, "date",  "avec positionnement (wip)"},
                                                {3, p_fdate, "date",  "avec sélecteur de date"}, {0} };
static const OwlSignature sig_fheure[]     = { {1, p_path,  "heure", "heure de modification"},
                                                {2, p_fdate, "heure", "avec positionnement (wip)"},
                                                {3, p_fdate, "heure", "avec sélecteur de date"}, {0} };
static const OwlSignature sig_fdh[]        = { {1, p_path,  "dateheure", "date+heure"},
                                                {2, p_fdate, "dateheure", "avec positionnement (wip)"},
                                                {3, p_fdate, "dateheure", "avec sélecteur de date"}, {0} };
static const OwlParam p_build_path[]       = { {"chemin", "chaîne", "dossier de base"},
                                                {"nom", "chaîne", "nom de fichier"},
                                                {"extension", "chaîne?", "extension (point ajouté si absent)"}, {0} };
static const OwlSignature sig_path_multi[] = { {2, p_build_path, "chaîne", "chemin construit"},
                                                {3, p_build_path, "chaîne", "chemin construit (avec extension)"}, {0} };
static const OwlSignature sig_change_ext[] = { {2, p_pp,   "chaîne", "nouveau chemin"}, {0} };
static const OwlSignature sig_basename[]   = { {1, p_path, "chaîne", "nom de fichier"}, {0} };
static const OwlParam p_env_var[]          = { {"nom", "chaîne", "nom exact de la variable d'environnement"},
                                                {"défaut", "chaîne?", "valeur si la variable est absente (défaut \"\")"},
                                                {0} };
static const OwlSignature sig_env_var[]    = { {1, p_env_var, "chaîne", "valeur de la variable, \"\" si absente"},
                                                {2, p_env_var, "chaîne", "valeur, ou défaut si absente"}, {0} };
static const OwlSignature sig_complete_rep[] = { {1, p_path, "chaîne", "chemin avec séparateur final"}, {0} };

/*  — ressources projet. */
static const OwlParam p_ressource[]        = { {"nom", "chaîne", "nom de fichier de la ressource déclarée"}, {0} };
static const OwlSignature sig_ressource_load[]   = { {1, p_ressource, "buffer", "contenu de la ressource"}, {0} };
static const OwlParam p_ressource_extrait[] = { {"nom", "chaîne", "nom de fichier de la ressource déclarée"},
                                                {"destination", "chaîne?", "fichier ou dossier cible (défaut : répertoire de données utilisateur)"}, {0} };
static const OwlSignature sig_ressource_extrait[] = { {1, p_ressource, "booléen", "succès de l'extraction"},
                                                       {2, p_ressource_extrait, "booléen", "succès de l'extraction"}, {0} };
static const OwlSignature sig_ressource_liste[]  = { {0, NULL, "tableau de chaînes", "noms de fichier des ressources déclarées"}, {0} };

/* Formes fonction des I/O sur un FichierDisque déjà ouvert : premier argument =
 * l'objet (jamais un entier). Pendants fonction des méthodes/propriétés fluent. */
static const OwlParam p_fd[]         = { {"fichier", "FichierDisque", "fichier ouvert"}, {0} };
static const OwlParam p_fd_taille[]  = { {"fichier", "FichierDisque", "fichier ouvert"},
                                         {"taille",  "entier", "nombre d'octets à lire"}, {0} };
static const OwlParam p_fd_contenu[] = { {"fichier",  "FichierDisque", "fichier ouvert"},
                                         {"contenu",  "chaîne|buffer", "données à écrire"}, {0} };
static const OwlParam p_fd_texte[]   = { {"fichier", "FichierDisque", "fichier ouvert"},
                                         {"texte",   "chaîne", "ligne à écrire (un saut de ligne est ajouté)"}, {0} };
static const OwlParam p_fd_position[]= { {"fichier",  "FichierDisque", "fichier ouvert"},
                                         {"position", "entier", "position absolue en octets depuis le début"}, {0} };

static const OwlSignature sig_fd_read[]      = { {2, p_fd_taille, "chaîne", "octets lus (\"\" en fin de fichier)"}, {0} };
static const OwlSignature sig_fd_readline[]  = { {1, p_fd, "chaîne", "ligne lue, sans le saut de ligne"}, {0} };
static const OwlSignature sig_fd_readall[]   = { {1, p_fd, "chaîne", "contenu restant depuis la position courante"}, {0} };
static const OwlSignature sig_fd_write[]     = { {2, p_fd_contenu, "entier", "nombre d'octets écrits (-1 sur erreur)"}, {0} };
static const OwlSignature sig_fd_writeline[] = { {2, p_fd_texte, "booléen", "succès"}, {0} };
static const OwlSignature sig_fd_close[]     = { {1, p_fd, "entier", "0 si fermé avec succès, -1 sur erreur"}, {0} };
static const OwlSignature sig_fd_seek[]      = { {2, p_fd_position, "booléen", "succès du déplacement"}, {0} };
static const OwlSignature sig_fd_eof[]       = { {1, p_fd, "booléen", "Vrai si la prochaine lecture serait en fin de fichier"}, {0} };

#define F_DEF(fr, en, cat, desc_fr, desc_en, sig, fn) \
    { .canonical = (fr), .nameEN = (en), .category = (cat), \
      .descFR = (desc_fr), .descEN = (desc_en), .signatures = (sig), .impl = (fn) }

/* Aliases legacy : meme native, noms historiques heritages. Resolus
 * par owl_registry_find (parcourt le champ aliases). N'apparaissent
 * pas comme entrees distinctes dans owl list natives. */
static const char* const ALIASES_fTaille[] = {
    "fTailleFichier", "fFileSize", NULL
};

static const OwlNativeDef DEFS_FILE[] = {
    F_DEF("fOuvre", "fOpen", "Fichiers",
        "Ouvre un fichier, retourne un FichierDisque.",
        "Open a file, return a FichierDisque.", sig_open, fn_fopen),
    F_DEF("fFichierExiste", "fFileExist", "Fichiers",
        "Vrai si un fichier existe.", "True if a file exists.",
        sig_path_bool, fn_ffichier_existe),
    F_DEF("fSupprime", "fDelete", "Fichiers",
        "Supprime un fichier.", "Delete a file.",
        sig_path_bool, fn_fdelete),
    F_DEF("fChargeTexte", "fLoadText", "Fichiers",
        "Charge le contenu complet d'un fichier texte. L'argument encodage "
        "optionnel (encUTF8 par défaut, encLatin1, encWindows1252, encUTF16LE, "
        "encUTF16BE) décode les octets du fichier vers la chaîne résultante. "
        "En cas d'erreur "
        "(fichier absent, permission refusée…), retourne une chaîne vide "
        "et positionne ErreurDétectée à Vrai ; ErreurInfo() donne le "
        "détail. Aucune exception levée — utiliser le pattern "
        "`Si ErreurDétectée Alors …` pour détecter l'échec.",
        "Load a text file's entire content. The optional encoding argument "
        "(encUTF8 by default, encLatin1, encWindows1252, encUTF16LE, "
        "encUTF16BE) decodes the file bytes into the resulting string. "
        "On failure (missing file, "
        "permission denied…), returns an empty string and sets "
        "ErrorOccurred to True ; ErrorInfo() yields details. No "
        "exception is raised — use the `If ErrorOccurred Then …` "
        "pattern to detect failure.",
        sig_load_text, fn_floadtext),
    F_DEF("fSauveTexte", "fSaveText", "Fichiers",
        "Enregistre une chaîne dans un fichier texte. L'argument encodage "
        "optionnel (encUTF8 par défaut, encLatin1, encWindows1252, encUTF16LE, "
        "encUTF16BE) transcode le contenu avant écriture. Retourne Vrai en cas de succès.",
        "Save a string to a text file. The optional encoding argument "
        "(encUTF8 by default, encLatin1, encWindows1252, encUTF16LE, "
        "encUTF16BE) transcodes the content before writing. Returns True on success.",
        sig_save_text, fn_fsavetext),

    /* Ressources projet (, ) */
    F_DEF("fChargeRessource", "fLoadResource", "Fichiers",
        "Charge le contenu d'une ressource déclarée du projet, désignée par son "
        "nom de fichier, sous forme de buffer. La ressource doit figurer dans le "
        "champ Ressources du projet. Un nom non déclaré positionne ErreurDétectée "
        "à Vrai et retourne un buffer vide (jamais d'échec silencieux).",
        "Load the content of a declared project resource, named by its file "
        "name, as a buffer. The resource must be listed in the project's "
        "Resources field. An undeclared name sets ErrorOccurred to True and "
        "returns an empty buffer (never a silent failure).",
        sig_ressource_load, fn_fcharge_ressource),
    F_DEF("fExtraitRessource", "fExtractResource", "Fichiers",
        "Extrait une ressource déclarée du projet vers un fichier sur disque et "
        "retourne Vrai en cas de succès. La destination peut être un fichier "
        "(répertoires parents créés au besoin, fichier existant écrasé) ou un "
        "répertoire existant (fichier créé dedans au nom de la ressource). Sans "
        "destination, la ressource est extraite dans le répertoire de données "
        "utilisateur. Un nom non déclaré positionne ErreurDétectée et retourne Faux.",
        "Extract a declared project resource to a file on disk and return True on "
        "success. The destination may be a file (parent directories created as "
        "needed, existing file overwritten) or an existing directory (file "
        "created inside, named after the resource). Without a destination, the "
        "resource is extracted to the user data directory. An undeclared name "
        "sets ErrorOccurred and returns False.",
        sig_ressource_extrait, fn_fextrait_ressource),
    F_DEF("fListeRessource", "fListResource", "Fichiers",
        "Énumère les noms de fichier des ressources déclarées du projet, sous "
        "forme d'un tableau de chaînes (ordre de déclaration).",
        "List the file names of the project's declared resources, as an array of "
        "strings (declaration order).",
        sig_ressource_liste, fn_fliste_ressource),

    /* Dossiers */
    { .canonical="fR\xc3\xa9pertoireExiste", .canonicalAscii="fRepertoireExiste",
      .nameEN="fDirectoryExist", .category="Fichiers",
      .descFR="Vrai si un dossier existe.", .descEN="True if a directory exists.",
      .signatures=sig_dir_bool, .impl=fn_dir_exists },
    { .canonical="fR\xc3\xa9pertoireCr\xc3\xa9" "e", .canonicalAscii="fRepertoireCree",
      .nameEN="fMakeDirectory", .category="Fichiers",
      .descFR="Crée un dossier (et parents si nécessaire).", .descEN="Create a directory (with parents).",
      .signatures=sig_dir_create, .impl=fn_dir_create },
    { .canonical="fR\xc3\xa9pertoireSupprime", .canonicalAscii="fRepertoireSupprime",
      .nameEN="fRemoveDirectory", .category="Fichiers",
      .descFR="Supprime un dossier.", .descEN="Delete a directory.",
      .signatures=sig_dir_rm, .impl=fn_dir_remove },
    { .canonical = "fListeR\xc3\xa9" "pertoire",
      .canonicalAscii = "fListeRepertoire",
      .nameEN = "fListDirectory",
      .category = "Fichiers",
      .descFR = "Liste les sous-répertoires d'un dossier (chemins complets, CRLF-séparés). Récursif par défaut.",
      .descEN = "List subdirectories (full paths, CRLF-separated). Recursive by default.",
      .signatures = sig_dir_list, .impl = fn_dir_list },
    F_DEF("fListeFichier", "fListFile", "Fichiers",
        "Liste les fichiers d'un dossier (chemins complets, CRLF-séparés). Récursif par défaut. Pattern avec * et ? supportés.",
        "List files in a directory (full paths, CRLF-separated). Recursive by default. Glob with * and ? supported.",
        sig_file_list, fn_file_list),
    { .canonical="fR\xc3\xa9pertoireEnCours", .canonicalAscii="fRepertoireEnCours",
      .nameEN="fCurrentDirectory", .category="Fichiers",
      .descFR="Sans arg : retourne le dossier courant. Avec un chemin : change le dossier courant et retourne le nouveau.",
      .descEN="No arg: returns current directory. With a path: changes current directory and returns new one.",
      .signatures=sig_cwd, .impl=fn_dir_cwd },
    F_DEF("fChangeRepertoire", "fChangeDir", "Fichiers",
        "Change le dossier courant.", "Change the current directory.",
        sig_dir_void, fn_dir_chdir),
    { .canonical="fR\xc3\xa9pertoireTemp", .canonicalAscii="fRepertoireTemp",
      .nameEN="fTempDirectory", .category="Fichiers",
      .descFR="Chemin du dossier temporaire système, terminé par un séparateur de répertoire.",
      .descEN="System temp directory path, ending with a directory separator.",
      .signatures=sig_no_arg, .impl=fn_dir_temp },
    { .canonical="fR\xc3\xa9pertoireExe", .canonicalAscii="fRepertoireExe",
      .nameEN="fExeDirectory", .category="Fichiers",
      .descFR="Répertoire contenant l'exécutable en cours. Chemin absolu, sans séparateur final.",
      .descEN="Directory containing the running executable. Absolute path, no trailing separator.",
      .signatures=sig_no_arg, .impl=fn_dir_exe },
    F_DEF("fDisqueEnCours", "fCurrentDrive", "Fichiers",
        "Identifiant du disque ou de la racine du système de fichiers du répertoire en cours "
        "(lettre de lecteur sous Windows, racine \"/\" ailleurs).",
        "Identifier of the drive or filesystem root of the current directory "
        "(drive letter on Windows, root \"/\" elsewhere).",
        sig_no_arg, fn_current_drive),
    { .canonical="fR\xc3\xa9pertoireGlobalUtilisateur", .canonicalAscii="fRepertoireGlobalUtilisateur",
      .nameEN="fGlobalDirectoryUser", .category="Fichiers",
      .descFR="Répertoire racine des données applicatives propres à l'utilisateur courant, "
              "partagé par toutes les applications. Chemin absolu, sans séparateur final.",
      .descEN="Root directory of application data specific to the current user, shared by all "
              "applications. Absolute path, no trailing separator.",
      .signatures=sig_no_arg, .impl=fn_global_dir_user },
    { .canonical="fR\xc3\xa9pertoireGlobalCommun", .canonicalAscii="fRepertoireGlobalCommun",
      .nameEN="fGlobalDirectoryCommon", .category="Fichiers",
      .descFR="Répertoire racine des données applicatives partagées entre tous les utilisateurs de la "
              "machine. Chemin absolu, sans séparateur final.",
      .descEN="Root directory of application data shared by all users of the machine. "
              "Absolute path, no trailing separator.",
      .signatures=sig_no_arg, .impl=fn_global_dir_common },
    { .canonical = "fR\xc3\xa9pertoireDonn\xc3\xa9" "esUtilisateur",
      .canonicalAscii = "fRepertoireDonneesUtilisateur",
      .nameEN = "fDataDirectoryUser",
      .category = "Fichiers",
      .descFR = "Répertoire de données de l'application courante, propre à l'utilisateur en cours "
                "(sous-dossier applicatif de fRépertoireGlobalUtilisateur). Chemin absolu, sans séparateur final.",
      .descEN = "Data directory of the current application, specific to the current user "
                "(application subfolder of fGlobalDirectoryUser). Absolute path, no trailing separator.",
      .signatures = sig_no_arg, .impl = fn_data_dir_user },
    { .canonical = "fR\xc3\xa9pertoireDonn\xc3\xa9" "esCommun",
      .canonicalAscii = "fRepertoireDonneesCommun",
      .nameEN = "fDataDirectoryCommon",
      .category = "Fichiers",
      .descFR = "Répertoire de données de l'application courante, partagé entre tous les utilisateurs "
                "(sous-dossier applicatif de fRépertoireGlobalCommun). Chemin absolu, sans séparateur final.",
      .descEN = "Data directory of the current application, shared by all users "
                "(application subfolder of fGlobalDirectoryCommon). Absolute path, no trailing separator.",
      .signatures = sig_no_arg, .impl = fn_data_dir_common },

    /* Fichier manipulation */
    { .canonical="fCr\xc3\xa9" "eLien", .canonicalAscii="fCreeLien",
      .nameEN="fCreateLink", .category="Fichiers",
      .descFR="Crée un lien vers un fichier existant : lien physique (fLienPhysique — "
              "le même contenu apparaît sous plusieurs chemins, même disque requis) ou "
              "lien symbolique (fLienSymbolique — pointeur résoluble vers la cible, "
              "cross-platform). Retourne Vrai si le lien a été créé. En cas d'échec "
              "(cible absente, privilèges insuffisants pour un lien symbolique…), retourne "
              "Faux et positionne ErreurDétectée à Vrai : aucun lien fantôme n'est créé, "
              "aucune exception n'est levée.",
      .descEN="Create a link to an existing file: a hard link (fLinkPhysical — the same "
              "content appears under several paths, same disk required) or a symbolic "
              "link (fLinkSymbolic — a resolvable pointer to the target, cross-platform). "
              "Returns True if the link was created. On failure (missing target, "
              "insufficient privileges for a symbolic link…), returns False and sets "
              "ErrorOccurred to True: no dangling link is created, no exception is raised.",
      .signatures=sig_creelien, .impl=fn_fcree_lien },
    F_DEF("fCopieFichier", "fCopyFile", "Fichiers",
        "Copie un fichier (ou un pattern glob avec frRécursif).",
        "Copy a file (or a glob pattern with frRecursive).", sig_copy_flags, fn_file_copy),
    F_DEF("fRenomme", "fRename", "Fichiers",
        "Renomme ou déplace un fichier.", "Rename or move a file.",
        sig_copy, fn_file_rename),
    { .canonical="fD\xc3\xa9placeFichier", .canonicalAscii="fDeplaceFichier",
      .nameEN="fMoveFile", .category="Fichiers",
      .descFR="Déplace un fichier, ou tous les fichiers d'un dossier correspondant à un masque (* / ?) vers une destination.",
      .descEN="Move a file, or every file in a directory matching a mask (* / ?) to a destination.",
      .signatures=sig_file_move, .impl=fn_file_move },
    { .canonical="fD\xc3\xa9" "coupe", .canonicalAscii="fDecoupe",
      .nameEN="fSplit", .category="Fichiers",
      .descFR="Découpe un fichier en plusieurs morceaux d'une taille maximale fixée en octets. "
              "Les morceaux sont nommés d'après le fichier de sortie suivi d'un indice (.001, .002, …), "
              "le dernier pouvant être partiel. Retourne le nombre de morceaux créés, 0 en cas d'erreur. "
              "Les morceaux se reconstituent avec fRegroupe.",
      .descEN="Split a file into several chunks of a fixed maximum size in bytes. "
              "Chunks are named after the output file followed by an index (.001, .002, …), "
              "the last one possibly partial. Returns the number of chunks created, 0 on error. "
              "Chunks are reassembled with fMerge.",
      .signatures=sig_fsplit, .impl=fn_fsplit },
    F_DEF("fRegroupe", "fMerge", "Fichiers",
        "Reconstruit un fichier à partir des morceaux produits par fDécoupe "
        "(le premier argument est la base, sans l'extension .001). Par défaut les "
        "morceaux sont conservés et une destination déjà présente provoque une erreur. "
        "Retourne le nombre de morceaux regroupés, 0 en cas d'erreur.",
        "Reassemble a file from the chunks produced by fSplit "
        "(the first argument is the base name, without the .001 extension). By default the "
        "chunks are kept and an already existing destination raises an error. "
        "Returns the number of chunks merged, 0 on error.",
        sig_fmerge, fn_fmerge),

    /* Chemin */
    F_DEF("fContentType", "fContentType", "Fichiers",
        "Renvoie le type MIME d'un fichier d'après son extension. Couvre les "
        "formats courants (images, documents, archives, texte, audio, vidéo, "
        "polices) ; une extension inconnue ou absente renvoie "
        "\"application/octet-stream\". N'accède pas au disque.",
        "Return a file's MIME type from its extension. Covers common formats "
        "(images, documents, archives, text, audio, video, fonts); an unknown "
        "or missing extension returns \"application/octet-stream\". Does not "
        "touch the disk.",
        sig_content_type, fn_fcontent_type),
    F_DEF("fEstUneImage", "fIsImage", "Fichiers",
        "Indique si un fichier sur disque ou un buffer correspond à une image, "
        "en analysant ses octets de signature (PNG, JPEG, GIF, BMP, WebP, "
        "TIFF, icône). Le test porte sur le contenu, pas sur l'extension.",
        "Tell whether a file on disk or a buffer is an image, by inspecting "
        "its signature bytes (PNG, JPEG, GIF, BMP, WebP, TIFF, icon). The test "
        "looks at content, not at the extension.",
        sig_est_image, fn_fest_une_image),
    F_DEF("fExtraitChemin", "fExtractPath", "Fichiers",
        "Extrait un composant d'un chemin (fDisque, fRepertoire, fFichier, fExtension).",
        "Extract a component of a path (fDisque, fRepertoire, fFichier, fExtension).",
        sig_extract, fn_path_extract),

    F_DEF("fCree", "fCreate", "Fichiers",
        "Crée un fichier externe et l'ouvre en lecture/écriture. Retourne un FichierDisque (Null si échec).",
        "Create an external file and open in read/write. Returns a FichierDisque (Null on failure).",
        sig_create, fn_fcreate),
    F_DEF("fChangeTaille", "fChangeSize", "Fichiers",
        "Tronque ou étend un fichier.", "Truncate or extend a file.",
        sig_trunc, fn_ftruncate),
    F_DEF("fAjouteTexte", "fAddText", "Fichiers",
        "Ajoute du texte à la fin d'un fichier. L'argument encodage optionnel "
        "(encUTF8 par défaut, encLatin1, encWindows1252, encUTF16LE, encUTF16BE) "
        "transcode le contenu avant ajout.",
        "Append text to a file. The optional encoding argument (encUTF8 by "
        "default, encLatin1, encWindows1252, encUTF16LE, encUTF16BE) transcodes "
        "the content before appending.",
        sig_save_text, fn_fappend_text),
    { .canonical="fIns\xc3\xa8reTexteAuD\xc3\xa9" "but",
      .canonicalAscii="fInsereTexteAuDebut",
      .nameEN="fInsertTextAtBeginning", .category="Fichiers",
      .descFR="Insère un texte en tête d'un fichier sans écraser le contenu "
              "déjà présent : tout l'ancien contenu est décalé après le texte "
              "inséré. Le fichier est créé s'il n'existe pas. Retourne Vrai en "
              "cas de succès.",
      .descEN="Insert text at the beginning of a file without overwriting the "
              "existing content: the whole previous content is shifted after "
              "the inserted text. The file is created if it does not exist. "
              "Returns True on success.",
      .signatures=sig_insert_text, .impl=fn_finsert_text_begin },
    F_DEF("fAjouteBuffer", "fAddBuffer", "Fichiers",
        "Ajoute un buffer à la fin d'un fichier.", "Append a buffer to a file.",
        sig_save_buf, fn_fappend_buffer),
    F_DEF("fChargeBuffer", "fLoadBuffer", "Fichiers",
        "Charge un fichier en buffer (offset/length optionnels).",
        "Load a file as buffer (optional offset/length).",
        sig_load_buf, fn_fload_buffer),
    F_DEF("fSauveBuffer", "fSaveBuffer", "Fichiers",
        "Enregistre un buffer dans un fichier.", "Save a buffer to a file.",
        sig_save_buf, fn_fsave_buffer),
    F_DEF("fCherche", "fFind", "Fichiers",
        "Recherche un motif dans le contenu d'un fichier ouvert, à partir de la "
        "position courante. Retourne l'offset en octets (base 0) du début de la "
        "première occurrence, -1 si le motif est absent. Le curseur est laissé "
        "sur l'occurrence trouvée.",
        "Search a pattern in an open file's content, starting from the current "
        "position. Returns the byte offset (0-based) of the start of the first "
        "match, -1 if the pattern is absent. The cursor is left on the match.",
        sig_fsearch, fn_fsearch),

    /* Entrées/sorties sur un FichierDisque ouvert — formes fonction (premier
     * argument = l'objet). Pendants des méthodes/propriétés fluent : les deux
     * formes produisent le même résultat. */
    F_DEF("fLit", "fRead", "Fichiers",
        "Lit un nombre donné d'octets depuis la position courante d'un fichier "
        "ouvert et les retourne sous forme de chaîne. Retourne une chaîne vide "
        "en fin de fichier.",
        "Read a given number of bytes from the current position of an open file "
        "and return them as a string. Returns an empty string at end of file.",
        sig_fd_read, fn_fread_bytes),
    F_DEF("fLitLigne", "fReadLine", "Fichiers",
        "Lit la ligne courante d'un fichier ouvert et avance jusqu'à la suivante. "
        "Le saut de ligne final n'est pas inclus dans la valeur retournée.",
        "Read the current line of an open file and advance to the next one. The "
        "trailing line break is not included in the returned value.",
        sig_fd_readline, fn_freadline),
    F_DEF("fLitTout", "fReadAll", "Fichiers",
        "Lit tout le contenu restant d'un fichier ouvert, depuis la position "
        "courante jusqu'à la fin, et le retourne sous forme de chaîne.",
        "Read all remaining content of an open file, from the current position to "
        "the end, and return it as a string.",
        sig_fd_readall, fn_freadall),
    F_DEF("fEcrit", "fWrite", "Fichiers",
        "Écrit une chaîne ou un buffer à la position courante d'un fichier "
        "ouvert. Retourne le nombre d'octets écrits, ou -1 sur erreur.",
        "Write a string or a buffer at the current position of an open file. "
        "Returns the number of bytes written, or -1 on error.",
        sig_fd_write, fn_fwrite),
    { .canonical = "f\xc3\x89" "critLigne", .canonicalAscii = "fEcritLigne",
      .nameEN = "fWriteLine", .category = "Fichiers",
      .descFR = "Écrit une chaîne suivie d'un saut de ligne à la position courante d'un "
                "fichier ouvert. Retourne Vrai en cas de succès.",
      .descEN = "Write a string followed by a line break at the current position of an "
                "open file. Returns True on success.",
      .signatures = sig_fd_writeline, .impl = fn_fwriteline },
    F_DEF("fFerme", "fClose", "Fichiers",
        "Ferme un fichier ouvert et libère la ressource associée. Retourne 0 si "
        "la fermeture réussit, -1 sur erreur.",
        "Close an open file and release the associated resource. Returns 0 when "
        "the close succeeds, -1 on error.",
        sig_fd_close, fn_fclose),
    F_DEF("fPositionne", "fSeek", "Fichiers",
        "Déplace le curseur d'un fichier ouvert à une position absolue, comptée "
        "en octets depuis le début. Retourne Vrai si le déplacement a réussi.",
        "Move the cursor of an open file to an absolute position, counted in "
        "bytes from the start. Returns True if the move succeeded.",
        sig_fd_seek, fn_fseek_abs),
    F_DEF("fFinFichier", "fEOF", "Fichiers",
        "Indique si la prochaine lecture d'un fichier ouvert atteindrait la fin "
        "du fichier (évaluation par anticipation, sans consommer d'octet).",
        "Tell whether the next read of an open file would reach the end of the "
        "file (look-ahead evaluation, without consuming any byte).",
        sig_fd_eof, fn_feof_lookahead),

    /* Métadonnées */
    /* fTailleFichier / fFileSize sont des aliases legacy : meme
     * semantique que fTaille forme chemin. Resolution via aliases. */
    { .canonical = "fTaille", .nameEN = "fSize",
      .aliases   = ALIASES_fTaille,
      .category  = "Fichiers",
      .descFR    = "Taille d'un fichier en octets (chemin).",
      .descEN    = "File size in bytes (path).",
      .signatures = sig_path_int, .impl = fn_fsize_path },
    F_DEF("fDate", "fDate", "Fichiers",
        "Date de dernière modification.", "Last modification date.",
        sig_fdate, fn_fdate),
    F_DEF("fHeure", "fTime", "Fichiers",
        "Heure de dernière modification.", "Last modification time.",
        sig_fheure, fn_fheure),
    F_DEF("fDateHeure", "fDateTime", "Fichiers",
        "Date et heure de dernière modification.", "Last modification date+time.",
        sig_fdh, fn_fdateheure),

    /* Chemin helpers */
    F_DEF("fSep", "fSep", "Fichiers",
        "Séparateur de chemin du système.", "System path separator.",
        sig_no_arg, fn_fsep),
    { .canonical      = "fS\xc3\xa9parateur",
      .canonicalAscii = "fSeparateur",
      .nameEN         = "fSeparator",
      .category       = "Fichiers",
      .descFR = "Uniformise les séparateurs d'un chemin (\\ et /). Sans second argument, "
                "cible le séparateur de la plateforme en cours ; avec fSéparateurUnix ou "
                "fSéparateurWindows, force la cible ; avec une chaîne, remplace chaque "
                "séparateur par cette chaîne. Pur calcul, aucun accès disque.",
      .descEN = "Normalize a path's separators (\\ and /). With no second argument, targets "
                "the current platform separator; with fSeparatorUnix or fSeparatorWindows, "
                "forces the target; with a string, replaces each separator by that string. "
                "Pure computation, no disk access.",
      .signatures = sig_fsep_norm, .impl = fn_fseparateur },
    { .canonical      = "fRelativise",
      .canonicalAscii = "fRelativise",
      .nameEN         = "fBuildRelativePath",
      .category       = "Fichiers",
      .descFR = "Construit le chemin relatif d'un fichier par rapport à un répertoire de "
                "référence. Par défaut (frelTout), autorise les remontées \"..\". Avec "
                "frelSousRépertoireUniquement, le fichier doit être contenu sous la "
                "référence, sinon son chemin d'origine est renvoyé. Si le relatif ne peut "
                "pas être construit (racines ou disques différents), renvoie le chemin "
                "d'origine. Pur calcul, aucun accès disque.",
      .descEN = "Build the relative path of a file with respect to a reference directory. "
                "By default (frelAll), allows \"..\" ascents. With frelSubdirectoryOnly, the "
                "file must be contained under the reference, otherwise its original path is "
                "returned. If no relative path can be built (different roots or drives), "
                "returns the original path. Pure computation, no disk access.",
      .signatures = sig_frel, .impl = fn_frelativise },
    F_DEF("fConstruitChemin", "fBuildPath", "Fichiers",
        "Construit un chemin à partir de plusieurs segments.",
        "Build a path from multiple segments.", sig_path_multi, fn_fbuild_path),
    F_DEF("fChangeExtension", "fChangeExtension", "Fichiers",
        "Change l'extension d'un nom de fichier.", "Change a filename's extension.",
        sig_change_ext, fn_fchange_ext),
    F_DEF("fNomFichier", "fFileName", "Fichiers",
        "Nom de fichier (sans dossier).", "Basename (without directory).",
        sig_basename, fn_fbasename),
    { .canonical      = "Compl\xc3\xa8" "teRep",
      .canonicalAscii = "CompleteRep",
      .nameEN         = "CompleteDir",
      .category       = "Fichiers",
      .descFR         = "Ajoute le séparateur de répertoire (\\\\ ou / selon plateforme) si absent.",
      .descEN         = "Append the platform's directory separator to the path if missing.",
      .signatures     = sig_complete_rep, .impl = fn_complete_rep },
    { .canonical="fR\xc3\xa9pertoireParent", .canonicalAscii="fRepertoireParent",
      .nameEN="fParentDirectory", .category="Fichiers",
      .descFR="Dossier parent d'un chemin.", .descEN="Parent directory of a path.",
      .signatures=sig_basename, .impl=fn_fparent },
    F_DEF("fFichierTemp", "fTempFile", "Fichiers",
        "Chemin unique pour un fichier temporaire (préfixe et dossier optionnels).",
        "Unique temp file path (optional prefix and directory).",
        sig_ftempname, fn_ftempname),

    F_DEF("fCompare", "fCompare", "Fichiers",
        "Compare le contenu de deux fichiers.", "Compare the content of two files.",
        sig_copy, fn_fcompare),
    { .canonical="fR\xc3\xa9pertoireTaille", .canonicalAscii="fRepertoireTaille",
      .nameEN="fDirectorySize", .category="Fichiers",
      .descFR="Taille totale d'un dossier (récursive).", .descEN="Total size of a directory (recursive).",
      .signatures=sig_path_int, .impl=fn_frepsize },
    { .canonical="fR\xc3\xa9pertoireCopie", .canonicalAscii="fRepertoireCopie",
      .nameEN="fCopyDirectory", .category="Fichiers",
      .descFR="Copie récursive d'un dossier.", .descEN="Recursive directory copy.",
      .signatures=sig_copy, .impl=fn_frepcopy },
    { .canonical="fR\xc3\xa9pertoireD\xc3\xa9place", .canonicalAscii="fRepertoireDeplace",
      .nameEN="fMoveDirectory", .category="Fichiers",
      .descFR="Déplace le contenu d'un dossier vers une destination. La source peut "
              "être un masque (* ou ?) : seules les entrées correspondantes sont "
              "déplacées, les autres restent en place. Le flag frRécursif est requis "
              "pour déplacer effectivement un contenu présent.",
      .descEN="Move the content of a directory to a destination. The source may be a "
              "mask (* or ?): only matching entries are moved, the rest stay in place. "
              "The frRecursive flag is required to actually move existing content.",
      .signatures=sig_dir_move, .impl=fn_dir_move },
    { .canonical="fR\xc3\xa9pertoireRenomme", .canonicalAscii="fRepertoireRenomme",
      .nameEN="fRenameDirectory", .category="Fichiers",
      .descFR="Renomme un répertoire.", .descEN="Rename a directory.",
      .signatures=sig_copy, .impl=fn_dir_rename },

    /* Système */
    F_DEF("SysVariableEnvironnement", "SysEnvironmentVariable", "Système",
        "Lit la valeur d'une variable d'environnement du système d'exploitation. "
        "La correspondance sur le nom est exacte et la valeur est retournée seule. "
        "Si la variable n'existe pas, retourne la valeur par défaut fournie en "
        "second argument, ou une chaîne vide à défaut. Pratique pour lire une "
        "configuration ou un secret hors du code source (identifiants de base, "
        "clés d'API), conformément à l'approche « configuration par l'environnement ».",
        "Read the value of an operating-system environment variable. The name match "
        "is exact and only the value is returned. When the variable does not exist, "
        "returns the default value given as second argument, or an empty string "
        "otherwise. Handy for reading configuration or a secret outside source code "
        "(database credentials, API keys), following the environment-based "
        "configuration approach.",
        sig_env_var, fn_sys_env_var),
};

#undef F_DEF

static const OwlConstDef FO_CONSTS[] = {
    /* Famille accès (mutex) */
    {"foLecture",              "Fichiers", INTEGER_VAL(FO_LECTURE),              "Ouverture en lecture seule.",                          "Open read-only.", "foRead"},
    {"foEcriture",             "Fichiers", INTEGER_VAL(FO_ECRITURE),             "Ouverture en écriture seule.",                         "Open write-only.", "foWrite"},
    {"foLectureEcriture",      "Fichiers", INTEGER_VAL(FO_LECTURE_ECRITURE),     "Ouverture en lecture/écriture (défaut).",              "Open read/write (default).", "foReadWrite"},
    {"foAjout",                "Fichiers", INTEGER_VAL(FO_AJOUT),                "Ouverture en ajout (position en fin de fichier).",     "Open for append.", "foAdd"},
    /* Famille création (mutex, combinable avec accès) */
    {"foCr\xc3\xa9" "ation",   "Fichiers", INTEGER_VAL(FO_CREATION),             "Crée ou écrase le fichier (combinable).",              "Create or overwrite (combinable).", "foCreate"},
    {"foCr\xc3\xa9" "ationSiInexistant", "Fichiers", INTEGER_VAL(FO_CREATION_SI_INEXISTANT), "Crée uniquement si le fichier n'existe pas.", "Create only if not exists.", "foCreateIfNotFound"},
    /* Famille blocage */
    {"foBloqueLecture",        "Fichiers", INTEGER_VAL(FO_BLOQUE_LECTURE),       "Empêche les autres processus de lire le fichier jusqu'à fFerme.", "Prevent other processes from reading the file until fClose.", "foReadLock"},
    {"foBloqueEcriture",       "Fichiers", INTEGER_VAL(FO_BLOQUE_ECRITURE),      "Empêche les autres processus d'ouvrir le fichier en écriture jusqu'à fFerme.", "Prevent other processes from opening the file for write until fClose.", "foWriteLock"},
    {"foSuppressionAutomatique","Fichiers",INTEGER_VAL(FO_SUPPRESSION_AUTO),     "Supprime le fichier automatiquement à fFerme.",       "Automatically delete the file at fClose.", "foAutomaticDeletion"},
    /* Optim */
    {"foAcc\xc3\xa8" "sS\xc3\xa9" "quentiel", "Fichiers", INTEGER_VAL(FO_ACCES_SEQUENTIEL), "Optimise pour lecture séquentielle (no-op OWL).", "Optimize for sequential read (no-op in OWL).", "foSequentialAccess"},
};

static const OwlConstDef FR_CONSTS[] = {
    {"frR\xc3\xa9" "cursif", "Fichiers", INTEGER_VAL(FR_RECURSIF),
        "Parcours récursif (défaut pour fListe*, opt-in pour fCopieFichier).",
        "Recursive walk (default for fListe*, opt-in for fCopieFichier).", "frRecursive"},
    {"frNonR\xc3\xa9" "cursif", "Fichiers", INTEGER_VAL(FR_NON_RECURSIF),
        "fListe*: limite le parcours au niveau 1.",
        "fListe*: limit walk to level 1.", "frNotRecursive"},
    {"frInterruptible", "Fichiers", INTEGER_VAL(FR_INTERRUPTIBLE),
        "fListe*: ESC interrompt le parcours (no-op en OWL CLI).",
        "fListe*: ESC interrupts walk (no-op in OWL CLI).", "fdInterruptible"},
    {"frInformationCompl\xc3\xa8" "te", "Fichiers", INTEGER_VAL(FR_INFORMATION_COMPLETE),
        "fListeFichier: chaque entrée = chemin+TAB+taille+TAB+date+TAB+attrs.",
        "fListFile: each entry = path+TAB+size+TAB+date+TAB+attrs.", "fdFullInformation"},
    {"frSansFichierCach\xc3\xa9", "Fichiers", INTEGER_VAL(FR_SANS_FICHIER_CACHE),
        "fListeFichier+frInformationComplète: ignore les fichiers cachés.",
        "fListFile+fdFullInformation: ignore hidden files.", "frNoHiddenFile"},
    {"frSansR\xc3\xa9" "pertoireCach\xc3\xa9", "Fichiers", INTEGER_VAL(FR_SANS_REPERTOIRE_CACHE),
        "fListeFichier+frInformationComplète: ignore les répertoires cachés.",
        "fListFile+fdFullInformation: ignore hidden directories.", "frNoHiddenDirectory"},
};

/* Constantes <Change> du callback de fListeFichier (doc 1000024673). */
static const OwlConstDef FL_CONSTS[] = {
    {"flFichier", "Fichiers", INTEGER_VAL(FL_FICHIER),
        "Callback fListeFichier: cas standard (suite du parcours).",
        "fListeFichier callback: standard case (continuing walk).", "flFile"},
    {"flPremierFichier", "Fichiers", INTEGER_VAL(FL_PREMIER_FICHIER),
        "Callback fListeFichier: première entrée listée dans le chemin.",
        "fListeFichier callback: first entry listed in the path.", "flFirstFile"},
    {"flChangeR\xc3\xa9pertoire", "Fichiers", INTEGER_VAL(FL_CHANGE_REPERTOIRE),
        "Callback fListeFichier: première entrée d'un nouveau sous-répertoire.",
        "fListeFichier callback: first entry of a new subdirectory.", "flChangeDirectory"},
};

static const OwlConstDef FDATE_CONSTS[] = {
    {"fModification", "Fichiers", INTEGER_VAL(FD_MODIFICATION),
        "fDate/fHeure/fDateHeure: date de dernière modification (défaut).",
        "fDate/fTime/fDateTime: last modification date (default).", "fModify"},
    /* fCréation : nameEN canon = "fCreation" == alias ASCII auto-genere de la
     * forme FR -> re-set runtime de la MEME cle a la MEME valeur (bénin),
     * posé pour satisfaire la digue nameEN. */
    {"fCr\xc3\xa9" "ation",  "Fichiers", INTEGER_VAL(FD_CREATION),
        "fDate/fHeure/fDateHeure: date de création du fichier.",
        "fDate/fTime/fDateTime: file creation date.", "fCreation"},
    {"fAcc\xc3\xa8s",     "Fichiers", INTEGER_VAL(FD_ACCES),
        "fDate/fHeure/fDateHeure: date du dernier accès.",
        "fDate/fTime/fDateTime: last access date.", "fAccess"},
};

/* Cibles de fSéparateur (<Séparateur> entier). Pas un enum : le paramètre
 * accepte aussi une chaîne arbitraire. */
static const OwlConstDef FSEP_CONSTS[] = {
    {"fS\xc3\xa9parateurPlateforme", "Fichiers", INTEGER_VAL(OWL_SEP_PLATFORM),
        "fSéparateur: normalise vers le séparateur de la plateforme en cours (défaut).",
        "fSeparator: normalize to the current platform separator (default).", "fSeparatorPlatform"},
    {"fS\xc3\xa9parateurUnix", "Fichiers", INTEGER_VAL(OWL_SEP_UNIX),
        "fSéparateur: normalise tous les séparateurs vers \"/\".",
        "fSeparator: normalize all separators to \"/\".", "fSeparatorUnix"},
    {"fS\xc3\xa9parateurWindows", "Fichiers", INTEGER_VAL(OWL_SEP_WINDOWS),
        "fSéparateur: normalise tous les séparateurs vers \"\\\".",
        "fSeparator: normalize all separators to \"\\\".", "fSeparatorWindows"},
};

/* Options de fDécoupe / fRegroupe. */
static const OwlConstDef FDR_CONSTS[] = {
    {"fSupprimeSource", "Fichiers", INTEGER_VAL(FDR_SUPPRIME_SOURCE),
        "fDécoupe/fRegroupe : supprime le(s) fichier(s) source au fur et à mesure du traitement.",
        "fSplit/fMerge: delete the source file(s) as the operation proceeds.", "fDeleteSource"},
    {"fSupprimeDestination", "Fichiers", INTEGER_VAL(FDR_SUPPRIME_DESTINATION),
        "fRegroupe : si le fichier de sortie existe déjà, le supprimer puis le recréer.",
        "fMerge: if the output file already exists, delete then recreate it.", "fDeleteDestination"},
};

/* Types de lien de fCréeLien. */
static const OwlConstDef FLINK_CONSTS[] = {
    {"fLienPhysique", "Fichiers", INTEGER_VAL(FLINK_PHYSICAL),
        "fCréeLien : crée un lien physique (le même contenu est accessible par plusieurs chemins, même disque requis).",
        "fCreateLink: create a hard link (the same content is reachable through several paths, same disk required).", "fLinkPhysical"},
    {"fLienSymbolique", "Fichiers", INTEGER_VAL(FLINK_SYMBOLIC),
        "fCréeLien : crée un lien symbolique (pointeur résoluble vers la cible, supprimer le lien n'affecte pas la cible).",
        "fCreateLink: create a symbolic link (a resolvable pointer to the target; deleting the link does not affect the target).", "fLinkSymbolic"},
};

/* Modes de fRelativise. */
static const OwlConstDef FREL_CONSTS[] = {
    {"frelTout", "Fichiers", INTEGER_VAL(OWL_REL_ALL),
        "fRelativise: relativise le chemin, remontées \"..\" autorisées (défaut).",
        "fBuildRelativePath: relativize the path, \"..\" ascents allowed (default).", "frelAll"},
    {"frelSousR\xc3\xa9pertoireUniquement", "Fichiers", INTEGER_VAL(OWL_REL_SUBDIR_ONLY),
        "fRelativise: relativise seulement si le fichier est sous la référence, "
        "sinon renvoie le chemin d'origine.",
        "fBuildRelativePath: relativize only if the file is under the reference, "
        "otherwise return the original path.", "frelSubdirectoryOnly"},
};

void stdlib_file_init(void) {
    owl_registry_register_module(DEFS_FILE,  (int)(sizeof(DEFS_FILE) /sizeof(DEFS_FILE[0])));
    owl_registry_register_enums (FILE_ENUMS, (int)(sizeof(FILE_ENUMS)/sizeof(FILE_ENUMS[0])));

    /* register_consts auto-enregistre dans vm.globals + auto-alias ASCII
     * (frRecursif/frNonRecursif/frInformationComplete/frSansFichierCache/
     * frSansRepertoireCache, flChangeRepertoire, etc.). */
    owl_registry_register_consts(FEXTRAIT_CONSTS,
        (int)(sizeof(FEXTRAIT_CONSTS)/sizeof(FEXTRAIT_CONSTS[0])));
    owl_registry_register_consts(FSEP_CONSTS, (int)(sizeof(FSEP_CONSTS)/sizeof(FSEP_CONSTS[0])));
    owl_registry_register_consts(FREL_CONSTS, (int)(sizeof(FREL_CONSTS)/sizeof(FREL_CONSTS[0])));
    owl_registry_register_consts(FO_CONSTS, (int)(sizeof(FO_CONSTS)/sizeof(FO_CONSTS[0])));
    owl_registry_register_consts(FR_CONSTS, (int)(sizeof(FR_CONSTS)/sizeof(FR_CONSTS[0])));
    owl_registry_register_consts(FL_CONSTS, (int)(sizeof(FL_CONSTS)/sizeof(FL_CONSTS[0])));
    owl_registry_register_consts(FDR_CONSTS, (int)(sizeof(FDR_CONSTS)/sizeof(FDR_CONSTS[0])));
    owl_registry_register_consts(FLINK_CONSTS, (int)(sizeof(FLINK_CONSTS)/sizeof(FLINK_CONSTS[0])));

    /* register_consts auto-enregistre dans vm.globals + auto-alias ASCII
     * (fCreation pour fCréation, fAcces pour fAccès, etc.). */
    owl_registry_register_consts(FDATE_CONSTS, (int)(sizeof(FDATE_CONSTS)/sizeof(FDATE_CONSTS[0])));

    /* Enregistre le parser de coerce dans le registre central. Le compilo
     * emettra __InstanceCoerce(v, "FichierDisque") qui dispatch ici. */
    owl_register_instance_coerce("FichierDisque", parse_to_fichierdisque);

    /* Prefix methods on FichierDisque (doc 1410088883).
     * Délèguent aux fn_* existantes, qui acceptent maintenant un handle
     * entier OU une instance FichierDisque via extract_file_handle. */
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Ferme",       fn_fclose,       1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Close",       fn_fclose,       1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Ecrit",       fn_fwrite,       2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Write",       fn_fwrite,       2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "EcritLigne",  fn_fwriteline,   2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "WriteLine",   fn_fwriteline,   2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "LitLigne",    fn_freadline,    1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "ReadLine",    fn_freadline,    1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "LitTout",     fn_freadall,     1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "ReadAll",     fn_freadall,     1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Lit",         fn_fread_bytes,  2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Read",        fn_fread_bytes,  2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Ouvre",       fn_fopen_method, -1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Open",        fn_fopen_method, -1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "ChangeTaille",fn_ftruncate,    2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "ChangeSize",  fn_ftruncate,    2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "NomFichier",  fn_fnom_fichier, 1);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "FileName",    fn_fnom_fichier, 1);
    /* .Cherche/.Search = content-search (fn_fsearch) : trouve un motif dans le
     * contenu du fichier. À ne pas confondre avec un seek — .Taille/.Positionne
     * ont été migrés en propriétés ..Taille / ..Position (cf. FIELDS_FichierDisque),
     * mais .Cherche reste une méthode (recherche, pas positionnement). */
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Cherche",     fn_fsearch,      2);
    owl_register_method(METHOD_TYPE_FICHIERDISQUE, "Search",      fn_fsearch,      2);
}
