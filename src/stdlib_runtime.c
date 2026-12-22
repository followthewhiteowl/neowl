// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* stdlib_runtime.c — Natives d'introspection de l'environnement OWL.
 *
 * Pour l'instant : OwlInfoLibrairies() / OwlLibraryInfo() qui retourne
 * un JSON listant les libraries embarquees dans le binaire avec leur
 * version et licence. Utile pour la conformite des licences open source
 * et pour debug.
 */

#include "owl_stdlib.h"
#include "owl_registry.h"
#include "vm.h"
/*  : skip section compile-aware d'owl_errors.h pour eviter la
 * collision TokenType (scanner.h vs winnt.h tire par windows.h sur Win32). */
#define OWL_ERRORS_SKIP_COMPILE_AWARE
#include "owl_errors.h"
#include "object.h"
#include "value.h"
#include "common.h"
#include "testing.h"
#include "sentinels.h"
#include "owl_process.h"
#include "owl_os.h"   /* owl_getenv — frontiere UTF-8 */

#ifdef OWL_HAS_GUI
#  include "owl_ui.h"
#endif

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#if defined(_WIN32)
/* GetUserNameA (advapi32) — évite d'inclure windows.h qui collisionne avec
 * TokenType (scanner.h) sous le build GUI. */
__declspec(dllimport) int __stdcall GetUserNameA(char* lpBuffer, unsigned long* pcbBuffer);
#else
#  include <unistd.h>
#  include <pwd.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#endif

/* Sommeil OS-level, utilisé seulement quand on tourne sans backend GUI
 * (OWL_HAS_GUI non défini). Avec GUI, owl_ui_wait_ms s'occupe de l'attente
 * et fait tourner l'event loop. */
#ifndef OWL_HAS_GUI
#  if defined(_WIN32)
#    include <windows.h>
static void owl_runtime_sleep_ms(int ms) { Sleep((DWORD)ms); }
#  else
#    include <time.h>
static void owl_runtime_sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}
#  endif
#endif

/* Versions hardcodees correspondant a ce qui est compile dans ce binaire :
 * qpdf 12.3.2 vient de CMakeLists::FetchContent (URL fixe), Qt6 6.8+ vient
 * du paquet MSYS2 ucrt64. Si on bumpe une version dans le build, on bumpe
 * ici. Le self-test-registry pourra etre etendu pour le verifier. */

/* Build statique liste les libs embedees au moment du build. Les flags
 * OWL_HAS_GUI / OWL_HAS_QPDF / OWL_GUI_STATIC sont definis via cmake. */
static Value fn_owl_info_librairies(int argCount, Value* args) {
    (void)argCount; (void)args;

    /* On construit le JSON en static buffer (~4 KB suffisent largement). */
    static char buf[4096];
    int n = 0;
    n += snprintf(buf + n, sizeof(buf) - n,
        "{\n"
        "  \"owl\": {\n"
        "    \"version\": \"%s\",\n"
        "    \"build\": \"%s\"\n"
        "  },\n",
        OWL_VERSION,
#ifdef OWL_GUI_STATIC
        "static"
#elif defined(OWL_HAS_GUI)
        "dynamic"
#else
        "cli"
#endif
    );

    /* Libs embarquees vendor/ (toutes static, dans le repo). */
    n += snprintf(buf + n, sizeof(buf) - n,
        "  \"vendor\": [\n"
        "    {\"name\": \"mbedtls\",   \"version\": \"3.6.x\",  \"license\": \"Apache-2.0\", \"role\": \"TLS pour HTTP/HTTPS\"},\n"
        "    {\"name\": \"miniz\",     \"version\": \"3.0.x\",  \"license\": \"MIT\",        \"role\": \"compression deflate / zip\"},\n"
        "    {\"name\": \"lzma_sdk\",  \"version\": \"24.x\",   \"license\": \"PublicDomain\",\"role\": \"compression LZMA\"},\n"
        "    {\"name\": \"pcre2\",     \"version\": \"10.45\",  \"license\": \"BSD-2\",      \"role\": \"regex\"},\n"
        "    {\"name\": \"md4c\",      \"version\": \"0.5.x\",  \"license\": \"MIT\",        \"role\": \"parser Markdown CommonMark+GFM\"},\n"
        "    {\"name\": \"ca-bundle\", \"version\": \"Mozilla\",\"license\": \"MPL-2.0\",    \"role\": \"certificats CA pour TLS\"}\n"
        "  ],\n");

#ifdef OWL_HAS_GUI
    /* Qt6 + qpdf : lies seulement dans owl.exe (pas la variante owl-cli). */
    n += snprintf(buf + n, sizeof(buf) - n,
        "  \"gui\": [\n"
        "    {\"name\": \"Qt6\",       \"version\": \"6.8+\",   \"license\": \"LGPL-3.0\",   \"role\": \"backend graphique + PDF rendering\"},\n"
        "    {\"name\": \"Liberation Fonts\", \"version\": \"2.x\", \"license\": \"OFL-1.1\", \"role\": \"polices embarquees Sans/Serif/Mono\"},\n"
        "    {\"name\": \"DejaVu Sans\", \"version\": \"2.37\",  \"license\": \"DejaVu/Bitstream\", \"role\": \"police Unicode large\"}");
#  ifdef OWL_HAS_QPDF
    n += snprintf(buf + n, sizeof(buf) - n,
        ",\n"
        "    {\"name\": \"qpdf\",      \"version\": \"12.3.2\", \"license\": \"Apache-2.0\", \"role\": \"post-traitement PDF (chiffrement, signets, metadata, attachments)\"},\n"
        "    {\"name\": \"zlib\",      \"version\": \"1.3.x\",  \"license\": \"zlib\",       \"role\": \"compression flate (dep qpdf)\"},\n"
        "    {\"name\": \"libjpeg\",   \"version\": \"3.x\",    \"license\": \"IJG\",        \"role\": \"compression JPEG (dep qpdf)\"}");
#  endif
    n += snprintf(buf + n, sizeof(buf) - n, "\n  ],\n");
#endif

    n += snprintf(buf + n, sizeof(buf) - n,
        "  \"crypto_provider\": \"%s\"\n"
        "}\n",
#ifdef OWL_HAS_QPDF
        "qpdf-native (sha2 + AES rijndael, cross-platform pur C++)"
#else
        "mbedtls (TLS uniquement, pas de chiffrement PDF)"
#endif
    );

    return OBJ_VAL(obj_copy_string(buf, n));
}

/* Identification de la plateforme d'execution. Doc : EnModeWindows /
 * EnModeLinux / EnModeAndroid / EnModeIOS retournent un booleen. Detection
 * compile-time via macros standard. */
static Value fn_en_mode_windows(int argCount, Value* args) {
    (void)argCount; (void)args;
#if defined(_WIN32)
    return BOOL_VAL(true);
#else
    return BOOL_VAL(false);
#endif
}

static Value fn_en_mode_linux(int argCount, Value* args) {
    (void)argCount; (void)args;
#if defined(__linux__) && !defined(__ANDROID__)
    return BOOL_VAL(true);
#else
    return BOOL_VAL(false);
#endif
}

static Value fn_en_mode_android(int argCount, Value* args) {
    (void)argCount; (void)args;
#if defined(__ANDROID__)
    return BOOL_VAL(true);
#else
    return BOOL_VAL(false);
#endif
}

static Value fn_en_mode_ios(int argCount, Value* args) {
    (void)argCount; (void)args;
#if defined(__APPLE__) && defined(__MACH__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
    return BOOL_VAL(true);
#else
    return BOOL_VAL(false);
#endif
}

static Value fn_en_mode_mac(int argCount, Value* args) {
    (void)argCount; (void)args;
#if defined(__APPLE__) && defined(__MACH__) && (!defined(TARGET_OS_IPHONE) || !TARGET_OS_IPHONE)
    return BOOL_VAL(true);
#else
    return BOOL_VAL(false);
#endif
}

/* Temporise([durée]) — met en pause l'exécution.
 *
 * Trois formes acceptées :
 *   entier  : nombre de centièmes de seconde (canon historique). Négatif
 *             accepté → ABS.
 *   Durée   : valeur native, utilise totalMs (toujours en absolu).
 *   chaîne  : forme courte "<n><unité>" (ms/cs/s/mn). Cf
 *             owl_duree_parse_short_form.
 *
 * Court-circuit total sous le runner de tests unitaires : la pause est
 * complètement ignorée (retour immédiat), ce qui garantit que les
 * scénarios mettant Temporise en jeu ne ralentissent pas la suite.
 *
 * Hors mode test, si OWL_HAS_GUI est défini, on délègue à owl_ui_wait_ms
 * avec pump_events=1 → l'interface reste fluide. Sinon, sommeil OS direct.
 *
 * Erreur soft (ErreurDétectée=Vrai) si le type d'argument est invalide
 * ou la chaîne non reconnue. */
static Value fn_temporise(int argCount, Value* args) {
    /* Sans argument : no-op silencieux. */
    if (argCount == 0) return NIL_VAL;
    if (argCount > 1) {
        owl_emit_native_error(E_NATIVE_ARG_INVALID, "Temporise",
                              "native", "Temporise", NULL);
        return NIL_VAL;
    }

    /* Validation du type AVANT le court-circuit test unitaire : un argument
     * invalide doit positionner ErreurDétectée même sous owl test, sinon les
     * tests ciblant la robustesse ne peuvent pas vérifier le contrat. */
    Value v = args[0];
    int64_t ms = 0;

    if (IS_INTEGER(v)) {
        int64_t cs = AS_INTEGER(v);
        if (cs < 0) cs = -cs;
        ms = cs * 10;
    } else if (IS_DURATION(v)) {
        int64_t t = AS_DURATION(v)->totalMs;
        if (t < 0) t = -t;
        ms = t;
    } else if (IS_STRING(v)) {
        ObjString* s = AS_STRING(v);
        int64_t parsed = owl_duree_parse_short_form(s->chars, s->length);
        if (parsed < 0) {
            owl_emit_native_error(E_NATIVE_ARG_INVALID, "Temporise",
                                  "native", "Temporise", NULL);
            return NIL_VAL;
        }
        ms = parsed;
    } else {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "Temporise",
                              "native", "Temporise",
                              "arg", "duree",
                              "expected", "entier, Duree ou chaine",
                              "actual", "autre",
                              NULL);
        return NIL_VAL;
    }

    /*  : sous le mode headless (owl test par defaut), on
     * court-circuite la pause effective pour ne pas ralentir la suite et
     * eviter qu'un test bloque sur une attente. */
    if (vm.headless_mode) return NIL_VAL;

    if (ms <= 0) return NIL_VAL;
    /* Clamp défensif : INT_MAX ms = ~24 jours, largement suffisant. */
    if (ms > 0x7FFFFFFFLL) ms = 0x7FFFFFFFLL;

#ifdef OWL_HAS_GUI
    owl_ui_wait_ms((int)ms, 1);
#else
    owl_runtime_sleep_ms((int)ms);
#endif
    return NIL_VAL;
}

/* RéseauUtilisateur() -> nom de l'utilisateur du système en cours de session.
 * Renvoie le seul login (pas le domaine). Chaîne vide si indéterminable. */
static Value fn_reseau_utilisateur(int argCount, Value* args) {
    (void)argCount; (void)args;
#if defined(_WIN32)
    char buf[256];
    unsigned long n = (unsigned long)sizeof(buf);
    if (GetUserNameA(buf, &n) && n > 0) {
        /* n inclut le terminateur nul : la longueur utile est n-1. */
        int len = (int)n - 1;
        if (len < 0) len = 0;
        return OBJ_VAL(obj_copy_string(buf, len));
    }
    const char* env = owl_getenv("USERNAME");
    if (env != NULL && env[0] != '\0') return OBJ_VAL(obj_copy_string(env, (int)strlen(env)));
    return OBJ_VAL(obj_copy_string("", 0));
#else
    struct passwd* pw = getpwuid(getuid());
    if (pw != NULL && pw->pw_name != NULL && pw->pw_name[0] != '\0') {
        return OBJ_VAL(obj_copy_string(pw->pw_name, (int)strlen(pw->pw_name)));
    }
    const char* env = owl_getenv("USER");
    if (env == NULL || env[0] == '\0') env = owl_getenv("LOGNAME");
    if (env != NULL && env[0] != '\0') return OBJ_VAL(obj_copy_string(env, (int)strlen(env)));
    return OBJ_VAL(obj_copy_string("", 0));
#endif
}

/* DonneIdentifiant() -> entier unique et croissant au sein d'un run.
 *
 * Compteur monotone demarre a 1 au premier appel, incremente de 1 a chaque
 * appel suivant. Ephemere : l'etat vit dans ce compteur statique, jamais
 * persiste ; chaque nouveau run du programme repart de 1.
 *
 * Int 32 bits volontaire (fidele au canon) : au-dela de 2^31-1 le compteur
 * deborde et revient dans le negatif (wrap signe). Documente cote desc.
 *
 * Pas d'atomique : la VM OWL reste strictement mono-thread (cf.
 * owl_parallel.c, qui ne fait tourner que des kernels numeriques sur des
 * double* bruts — aucun appel de native ne franchit la frontiere de thread).
 * Un simple compteur statique suffit donc.
 *
 * Doc canon de reference : TraitementDonnees/Donnees/Autres/3013028.md. */
static Value fn_donne_identifiant(int argCount, Value* args) {
    (void)argCount; (void)args;
    static int32_t counter = 0;
    counter++;
    return INTEGER_VAL((int64_t)counter);
}

/* OuvreURL(url) — ouvre l'URL dans le gestionnaire par defaut du systeme
 * (navigateur pour http/https, application associee pour mailto:, etc.).
 * Retourne Vrai si le lancement a reussi, Faux sinon.
 *
 * Aucune injection shell possible : sous Windows via le handler par defaut
 * (l'URL ne transite jamais par cmd.exe) ; sous Unix via fork + execlp avec l'URL
 * passee en argv brut (jamais interpretee par un shell). */
static Value fn_ouvre_url(int argCount, Value* args) {
    if (argCount < 1 || !IS_STRING(args[0])) {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "OuvreURL",
                              "native", "OuvreURL",
                              "arg", "url",
                              "expected", "chaine",
                              "actual", "autre",
                              NULL);
        return BOOL_VAL(false);
    }
    const char* url = AS_CSTRING(args[0]);
#if defined(_WIN32)
    /* Frontiere UTF-8 : owl_shellexecute convertit l'URL en UTF-16 et applique
     * la regle Win32 (retour > 32 = succes) via ShellExecuteW. */
    return BOOL_VAL(owl_shellexecute("open", url, NULL));
#else
#  if defined(__APPLE__)
    const char* launcher = "open";
#  else
    const char* launcher = "xdg-open";
#  endif
    /* Double-fork : le petit-enfant qui exec le lanceur est reparente a init,
     * ce qui evite tout zombie cote OWL. Le fork intermediaire est reape
     * immediatement par waitpid. On ne peut pas savoir si execlp a reussi
     * (petit-enfant detache) : le succes reflete l'aboutissement du fork. */
    pid_t pid = fork();
    if (pid < 0) return BOOL_VAL(false);
    if (pid == 0) {
        pid_t grandchild = fork();
        if (grandchild == 0) {
            execlp(launcher, launcher, url, (char*)NULL);
            _exit(127);  /* execlp a echoue */
        }
        _exit(grandchild < 0 ? 127 : 0);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return BOOL_VAL(false);
    return BOOL_VAL(WIFEXITED(status) && WEXITSTATUS(status) == 0);
#endif
}

/* ============================================================
 * ExecuteCommande — lancement synchrone d'un process externe.
 * ============================================================ */

/* Lecture d'un champ scalaire d'une instance CommandeOptions (par nom de
 * stockage ASCII). GC-safe : pas d'allocation, l'instance est racine (arg VM). */
static int opt_int(ObjInstance* inst, const char* champ, int def) {
    if (!inst) return def;
    Value v;
    ObjString* k = obj_copy_string(champ, (int)strlen(champ));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&inst->fields, k, &v);
    vm_pop();
    if (ok && IS_INTEGER(v)) return (int)AS_INTEGER(v);
    return def;
}

static const char* opt_str(ObjInstance* inst, const char* champ) {
    if (!inst) return "";
    Value v;
    ObjString* k = obj_copy_string(champ, (int)strlen(champ));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&inst->fields, k, &v);
    vm_pop();
    if (ok && IS_STRING(v)) return AS_CSTRING(v);
    return "";
}

static int opt_bool(ObjInstance* inst, const char* champ, int def) {
    if (!inst) return def;
    Value v;
    ObjString* k = obj_copy_string(champ, (int)strlen(champ));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&inst->fields, k, &v);
    vm_pop();
    if (ok && IS_BOOL(v)) return AS_BOOL(v) ? 1 : 0;
    return def;
}

static ObjAssocArray* opt_assoc(ObjInstance* inst, const char* champ) {
    if (!inst) return NULL;
    Value v;
    ObjString* k = obj_copy_string(champ, (int)strlen(champ));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&inst->fields, k, &v);
    vm_pop();
    if (ok && IS_ASSOC_ARRAY(v)) return AS_ASSOC_ARRAY(v);
    return NULL;
}

static OwlProcStreamMode map_stream_mode(int sentinel, int isStderr) {
    switch (sentinel) {
        case OWL_CMD_CAPTURE:  return OWL_PROC_STREAM_CAPTURE;
        case OWL_CMD_CONSOLE:  return OWL_PROC_STREAM_CONSOLE;
        case OWL_CMD_IGNORE:   return OWL_PROC_STREAM_IGNORE;
        case OWL_CMD_FUSIONNE: return isStderr ? OWL_PROC_STREAM_MERGE
                                               : OWL_PROC_STREAM_CAPTURE;
        default:               return OWL_PROC_STREAM_CAPTURE;
    }
}

/* ExécuteCommande(programme [, arguments] [, options]) -> CommandeRésultat.
 * Bloquante par défaut : spawn direct (aucun shell), attend la fin ou le
 * Timeout, et rend un objet structuré. Si options..Détaché = Vrai : lance
 * l'enfant détaché (fire-and-forget), ne capture rien et rend la main aussitôt
 * avec le PID (Succès/PID renseignés, flux vides, CodeRetour 0, Expiré Faux). */
static Value fn_execute_commande(int argCount, Value* args) {
    if (argCount < 1 || !IS_STRING(args[0])) {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, "Ex\xc3\xa9" "cuteCommande",
                              "native", "Ex\xc3\xa9" "cuteCommande",
                              "arg", "programme",
                              "expected", "chaine",
                              "actual", "autre",
                              NULL);
        return NIL_VAL;
    }

    const char* program = AS_CSTRING(args[0]);

    /* Résolution positionnelle : arguments (tableau) avant options (instance). */
    ObjArray*    argsArr = NULL;
    ObjInstance* opt     = NULL;
    if (argCount >= 2) {
        if (IS_ARRAY(args[1]))         argsArr = AS_ARRAY(args[1]);
        else if (IS_INSTANCE(args[1])) opt     = AS_INSTANCE(args[1]);
    }
    if (argCount >= 3 && IS_INSTANCE(args[2])) opt = AS_INSTANCE(args[2]);

    /* argv : un élément de liste = un argv, verbatim (aucun re-découpage). Les
     * éléments non-chaîne sont ignorés par sécurité (le type déclaré est
     * tableau de chaînes). */
    int argc = 0;
    const char** argv = NULL;
    if (argsArr != NULL && argsArr->elements.count > 0) {
        argv = (const char**)malloc((size_t)argsArr->elements.count * sizeof(char*));
        if (argv == NULL) {
            owl_emit_native_error(E_NATIVE_ARG_INVALID, "Ex\xc3\xa9" "cuteCommande",
                                  "native", "Ex\xc3\xa9" "cuteCommande", NULL);
            return NIL_VAL;
        }
        for (int i = 0; i < argsArr->elements.count; i++) {
            Value e = argsArr->elements.values[i];
            argv[argc++] = IS_STRING(e) ? AS_CSTRING(e) : "";
        }
    }

    /* Options. */
    int modeSortie = opt_int(opt, "ModeSortie", OWL_CMD_CAPTURE);
    int modeErreur = opt_int(opt, "ModeErreur", OWL_CMD_CAPTURE);
    const char* cwd = opt_str(opt, "RepertoireTravail");
    int timeout     = opt_int(opt, "Timeout", 0);
    const char* stdinData = opt_str(opt, "EntreeStandard");
    int detached    = opt_bool(opt, "Detache", 0);

    if (modeSortie == OWL_CMD_FUSIONNE) {
        /* cmdFusionne illégal sur ModeSortie : signalé, rabattu sur cmdCapture. */
        owl_emit_native_error(E_NATIVE_ARG_INVALID, "Ex\xc3\xa9" "cuteCommande",
                              "native", "Ex\xc3\xa9" "cuteCommande", NULL);
        modeSortie = OWL_CMD_CAPTURE;
    }

    /* Overlay d'environnement depuis le tableau associatif. */
    const char** envKeys = NULL;
    const char** envVals = NULL;
    int envCount = 0;
    ObjAssocArray* envAssoc = opt_assoc(opt, "Environnement");
    if (envAssoc != NULL && envAssoc->count > 0) {
        envKeys = (const char**)malloc((size_t)envAssoc->count * sizeof(char*));
        envVals = (const char**)malloc((size_t)envAssoc->count * sizeof(char*));
        if (envKeys && envVals) {
            for (int i = 0; i < envAssoc->count; i++) {
                if (envAssoc->keys[i] == NULL) continue;
                Value vv = envAssoc->values[i];
                envKeys[envCount] = envAssoc->keys[i]->chars;
                envVals[envCount] = IS_STRING(vv) ? AS_CSTRING(vv) : "";
                envCount++;
            }
        }
    }

    OwlProcSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.program    = program;
    spec.argv       = argv;
    spec.argc       = argc;
    spec.cwd        = (cwd != NULL && cwd[0] != '\0') ? cwd : NULL;
    spec.stdoutMode = map_stream_mode(modeSortie, 0);
    spec.stderrMode = map_stream_mode(modeErreur, 1);
    spec.timeoutMs  = (long)timeout;
    spec.stdinData  = (stdinData != NULL && stdinData[0] != '\0') ? stdinData : NULL;
    spec.stdinLen   = spec.stdinData ? strlen(spec.stdinData) : 0;
    spec.envKeys    = envKeys;
    spec.envVals    = envVals;
    spec.envCount   = envCount;
    spec.detached   = detached;

    OwlProcResult pr;
    int rc = owl_process_run(&spec, &pr);

    free(argv);
    free(envKeys);
    free(envVals);

    int launched = (rc == 0 && pr.launched);
    int exitCode = launched ? pr.exitCode : -1;
    int timedOut = launched ? pr.timedOut : 0;
    long pid     = launched ? pr.pid : 0;
    bool succes  = launched && exitCode == 0 && !timedOut;

    /* Construction de l'instance CommandeRésultat (discipline GC : racine avant
     * les inst_field_set_* qui allouent). */
    ObjString* tname = obj_copy_string("CommandeResultat", 16);
    vm_push(OBJ_VAL(tname));
    ObjInstance* result = obj_new_instance(tname);
    vm_pop();
    vm_push(OBJ_VAL(result));

    inst_field_set_bool(result, "Succes",     succes);
    inst_field_set_int (result, "CodeRetour", (int64_t)exitCode);
    /* Les buffers capturés ne sont pas NUL-terminés : copie explicite par longueur. */
    {
        ObjString* so = obj_copy_string(pr.out ? pr.out : "", (int)pr.outLen);
        vm_push(OBJ_VAL(so));
        inst_field_set_value(result, "Sortie", OBJ_VAL(so));
        vm_pop();
        ObjString* se = obj_copy_string(pr.err ? pr.err : "", (int)pr.errLen);
        vm_push(OBJ_VAL(se));
        inst_field_set_value(result, "SortieErreur", OBJ_VAL(se));
        vm_pop();
    }
    inst_field_set_int (result, "PID",    (int64_t)pid);
    inst_field_set_bool(result, "Expire", timedOut != 0);

    owl_process_result_free(&pr);

    vm_pop();  /* result (retourné ci-dessous, vivant via la valeur de retour) */
    return OBJ_VAL(result);
}

/* ----- Enum cmd* (destination d'un flux) ----- */
static const char* const E_cmdFlux_values[] = {
    "cmdCapture", "cmdConsole", "cmdIgnore", "cmdFusionne", NULL
};
const OwlEnum E_cmdFlux = {
    .name="cmdFlux", .nameEN="cmdStream", .category="Syst\xc3\xa8me",
    .descFR="Destination d'un flux (sortie standard ou sortie d'erreur) d'un programme lancé par ExécuteCommande.",
    .descEN="Destination for a stream (standard output or error output) of a program launched by RunCommand.",
    .values=E_cmdFlux_values, .combinable=false
};

static const OwlEnum* const RUNTIME_ENUMS[] = { &E_cmdFlux };

static const OwlConstDef RUNTIME_CONSTS[] = {
    {"cmdCapture",  "Syst\xc3\xa8me", INTEGER_VAL(OWL_CMD_CAPTURE),
     "Le flux est gardé et devient lisible dans ..Sortie / ..SortieErreur (défaut).",
     "The stream is kept and becomes readable in ..Output / ..ErrorOutput (default).", "cmdCapture"},
    {"cmdConsole",  "Syst\xc3\xa8me", INTEGER_VAL(OWL_CMD_CONSOLE),
     "Le flux est renvoyé directement sur le terminal courant (hérité), sans être gardé.",
     "The stream is passed straight to the current terminal (inherited), not kept.", "cmdConsole"},
    {"cmdIgnore",   "Syst\xc3\xa8me", INTEGER_VAL(OWL_CMD_IGNORE),
     "Le flux est jeté (aucune trace conservée).",
     "The stream is discarded (nothing is kept).", "cmdIgnore"},
    {"cmdFusionne", "Syst\xc3\xa8me", INTEGER_VAL(OWL_CMD_FUSIONNE),
     "Réservé à ModeErreur : la sortie d'erreur est versée dans la sortie standard ; tout arrive dans ..Sortie.",
     "For ErrorMode only: error output is merged into standard output; everything lands in ..Output.", "cmdMerge"},
};

/* ============================================================
 * Registry
 * ============================================================ */

static const OwlParam p_simple[]  = {{0}};
static const OwlSignature sig_owl_info[] = {
    {0, p_simple, "cha\xc3\xaene", "JSON listant les libs embarquees"},
    {0}
};
static const OwlSignature sig_en_mode[] = {
    {0, p_simple, "bool\xc3\xa9" "en", "Vrai/Faux"},
    {0}
};
static const OwlSignature sig_str_no_arg[] = {
    {0, p_simple, "cha\xc3\xaene", "cha\xc3\xaene r\xc3\xa9sultat"},
    {0}
};
static const OwlSignature sig_int_no_arg[] = {
    {0, p_simple, "entier", "entier r\xc3\xa9sultat"},
    {0}
};

static const OwlParam p_ouvre_url[] = {
    {"url", "cha\xc3\xaene", "URL ou cible \xc3\xa0 ouvrir (http, https, mailto, ...)"},
    {0}
};
static const OwlSignature sig_ouvre_url[] = {
    {1, p_ouvre_url, "bool\xc3\xa9" "en", "Vrai si le lancement a r\xc3\xa9ussi"},
    {0}
};

/* Param de Temporise : accepte entier (centièmes), Durée, ou chaîne courte. */
static const OwlParam p_temporise[] = {
    {"dur\xc3\xa9" "e", "entier|dur\xc3\xa9" "e|cha\xc3\xaene",
     "entier (centi\xc3\xa8mes), Dur\xc3\xa9" "e, ou cha\xc3\xaene courte (\"200ms\", \"1s\", \"10cs\", \"5mn\")"},
    {0}
};
static const OwlSignature sig_temporise[] = {
    {0, NULL,        "rien", "no-op imm\xc3\xa9" "diat"},
    {1, p_temporise, "rien", "met en pause pendant la dur\xc3\xa9" "e indiqu\xc3\xa9" "e"},
    {0}
};

/* ExécuteCommande(programme [, arguments] [, options]) */
static const OwlParam p_execute_commande[] = {
    {"programme", "cha\xc3\xaene",
     "chemin ou nom de l'ex\xc3\xa9" "cutable, lanc\xc3\xa9 directement (sans shell)"},
    {"arguments", "tableau de cha\xc3\xaenes",
     "arguments pass\xc3\xa9s tels quels (un \xc3\xa9l\xc3\xa9ment = un argument, aucun d\xc3\xa9" "coupage)"},
    {"options",   "CommandeOptions",
     "options de lancement (modes de flux, r\xc3\xa9pertoire, timeout, entr\xc3\xa9" "e, environnement)"},
    {0}
};
static const OwlSignature sig_execute_commande[] = {
    {1, p_execute_commande, "CommandeR\xc3\xa9sultat", "r\xc3\xa9sultat du programme lanc\xc3\xa9"},
    {2, p_execute_commande, "CommandeR\xc3\xa9sultat", "r\xc3\xa9sultat du programme lanc\xc3\xa9"},
    {3, p_execute_commande, "CommandeR\xc3\xa9sultat", "r\xc3\xa9sultat du programme lanc\xc3\xa9"},
    {0}
};

static const OwlNativeDef DEFS[] = {
    { .canonical="OwlInfoLibrairies",  .nameEN="OwlLibraryInfo",
      .category="Runtime",
      .descFR="Retourne un JSON listant les libraries embarquees dans ce binaire OWL avec leur version et licence (utile pour conformite legale et debug). Inclut OWL lui-même, les libs vendor (mbedtls, miniz, pcre2...), et selon le build : backend graphique, fontes, generateur PDF.",
      .descEN="Returns a JSON listing the libraries embedded in this OWL binary with their version and license (useful for legal compliance and debug). Includes OWL itself, vendor libs (mbedtls, miniz, pcre2...), and per build: graphics backend, fonts, PDF generator.",
      .signatures=sig_owl_info, .impl=fn_owl_info_librairies },
    { .canonical="R\xc3\xa9seauUtilisateur", .canonicalAscii="ReseauUtilisateur",
      .nameEN="NetworkUser", .category="Runtime",
      .descFR="Renvoie le nom de l'utilisateur du système en cours de session (login seul, sans domaine). Chaîne vide si l'identité ne peut être déterminée.",
      .descEN="Returns the name of the operating-system user of the current session (login only, no domain). Empty string if the identity cannot be determined.",
      .signatures=sig_str_no_arg, .impl=fn_reseau_utilisateur },
    { .canonical="DonneIdentifiant", .nameEN="GetIdentifier", .category="Runtime",
      .descFR="Renvoie un entier unique et croissant a chaque appel au sein d'un meme run : le premier appel renvoie 1, le deuxieme 2, et ainsi de suite (increment de 1). Pratique pour fabriquer des noms ou alias uniques pendant l'execution. L'etat n'est pas conserve d'un run a l'autre : chaque nouvelle execution repart de 1. L'identifiant est un entier 32 bits ; au-dela de sa valeur maximale, il repasse dans les valeurs negatives.",
      .descEN="Returns a unique, increasing integer on each call within a single run: the first call returns 1, the second 2, and so on (step of 1). Handy to build unique names or aliases during execution. The state is not kept between runs: each new execution restarts from 1. The identifier is a 32-bit integer; beyond its maximum value, it wraps around into negative values.",
      .signatures=sig_int_no_arg, .impl=fn_donne_identifiant },
    { .canonical="OuvreURL", .nameEN="OpenURL", .category="Syst\xc3\xa8me",
      .descFR="Ouvre une URL dans le gestionnaire par defaut du systeme : le navigateur pour http et https, l'application associee pour les autres schemas (mailto, tel, ...). Renvoie Vrai si le lancement a reussi, Faux sinon.",
      .descEN="Opens a URL in the operating-system default handler: the browser for http and https, the associated application for other schemes (mailto, tel, ...). Returns True if the launch succeeded, False otherwise.",
      .signatures=sig_ouvre_url, .impl=fn_ouvre_url },
    { .canonical="Ex\xc3\xa9" "cuteCommande", .canonicalAscii="ExecuteCommande",
      .nameEN="RunCommand", .category="Syst\xc3\xa8me",
      .descFR="Lance un programme externe directement (sans passer par un shell : aucun re-decoupage des arguments), attend sa fin ou son Timeout, puis renvoie un CommandeResultat decrivant l'execution : succes, code de retour, sortie standard, sortie d'erreur, PID, depassement de delai. Les arguments se passent en tableau de chaines (un element = un argument). Un CommandeOptions optionnel pilote la capture des flux, le repertoire de travail, le delai maximal, l'entree standard et un overlay de variables d'environnement. Si le programme est introuvable, l'echec est propre (..Succes = Faux).",
      .descEN="Launches an external program directly (no shell involved: arguments are never re-split), waits for it to finish or time out, then returns a CommandResult describing the run: success, exit code, standard output, error output, PID, timeout. Arguments are passed as an array of strings (one element = one argument). An optional CommandOptions drives stream capture, working directory, timeout, standard input and an environment-variable overlay. If the program cannot be found, the failure is clean (..Success = False).",
      .signatures=sig_execute_commande, .impl=fn_execute_commande },
    { .canonical="EnModeWindows", .nameEN="InWindowsMode", .category="Runtime",
      .descFR="Renvoie Vrai si le code s'execute sur Windows.",
      .descEN="Returns True if the code is running on Windows.",
      .signatures=sig_en_mode, .impl=fn_en_mode_windows },
    { .canonical="EnModeLinux", .nameEN="InLinuxMode", .category="Runtime",
      .descFR="Renvoie Vrai si le code s'execute sur Linux (hors Android).",
      .descEN="Returns True if the code is running on Linux (excluding Android).",
      .signatures=sig_en_mode, .impl=fn_en_mode_linux },
    { .canonical="EnModeAndroid", .nameEN="InAndroidMode", .category="Runtime",
      .descFR="Renvoie Vrai si le code s'execute sur Android.",
      .descEN="Returns True if the code is running on Android.",
      .signatures=sig_en_mode, .impl=fn_en_mode_android },
    { .canonical="EnModeIOS", .nameEN="InIOSMode", .category="Runtime",
      .descFR="Renvoie Vrai si le code s'execute sur iOS.",
      .descEN="Returns True if the code is running on iOS.",
      .signatures=sig_en_mode, .impl=fn_en_mode_ios },
    { .canonical="EnModeMac", .nameEN="InMacMode", .category="Runtime",
      .descFR="Renvoie Vrai si le code s'execute sur macOS.",
      .descEN="Returns True if the code is running on macOS.",
      .signatures=sig_en_mode, .impl=fn_en_mode_mac },
    { .canonical="Temporise", .nameEN="Wait", .category="Runtime",
      .descFR="Met en pause l'execution pendant la duree indiquee. Accepte un entier (centiemes de seconde), une Duree, ou une chaine courte (\"200ms\", \"1s\", \"10cs\", \"5mn\"). Sans argument ou avec 0, ne fait rien. Sous le runner de tests unitaires, la pause est court-circuitee. L'interface utilisateur reste fluide pendant l'attente quand un backend graphique est actif.",
      .descEN="Pauses execution for the given duration. Accepts an integer (hundredths of a second), a Duration, or a short string (\"200ms\", \"1s\", \"10cs\", \"5mn\"). With no argument or 0, does nothing. Under the unit test runner, the pause is short-circuited. The user interface remains responsive while waiting when a graphical backend is active.",
      .signatures=sig_temporise, .impl=fn_temporise },
};

void stdlib_runtime_init(void) {
    owl_registry_register_module(DEFS, (int)(sizeof(DEFS)/sizeof(DEFS[0])));
    owl_registry_register_enums(RUNTIME_ENUMS,
        (int)(sizeof(RUNTIME_ENUMS)/sizeof(RUNTIME_ENUMS[0])));
    owl_registry_register_consts(RUNTIME_CONSTS,
        (int)(sizeof(RUNTIME_CONSTS)/sizeof(RUNTIME_CONSTS[0])));
}
