// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* ================================================================
 * PROJECT RUNTIME — execution & build (scinde de project.c)
 * ================================================================
 * Partie LOURDE du modele de projet : execution (call_project_teardown,
 * project_run) et packaging (build_project). Tire le compilateur + la VM
 * (compile_in_project, InterpretResult). Separe de project.c (decouverte +
 * IO, compiler-free) pour que owl-lsp.exe puisse linker la decouverte sans
 * embarquer le runtime.
 * ================================================================ */

#include "project.h"
#include "prescan.h"
#include "compiler.h"
#include "memory.h"
#include "owl_os.h"   /* owl_fopen / owl_opendir / owl_getenv / owl_fullpath / owl_remove — frontiere UTF-8 */
#include "startup_window.h"  /* owl_run_startup_window : fenetre de demarrage ouverte AVANT le teardown Fermeture() */
#include "owl_errors.h"  /* owl_error_render_lang_is_en : chrome owl-build bilingue */
#include "miniz.h"       /* deflate du source embarque dans le bundle genere (spike ) */
/* owl_service_registry_count : detection ServiceREST au build */
#include "service_decl.h"
/* owl_service_static_mount_* : enumeration des montages statiques a embarquer
 * dans l'exe serveur. */
#include "http_service_runtime.h"
/*  — OwlTelemetrieConfig + flush de teardown pour l'activation
 * declarative de la telemetrie (bloc Projet..Télémétrie). */
#include "owl_telemetrie.h"

/*  — active la telemetrie depuis la config declarative du bloc Projet
 * (definie dans stdlib_telemetrie.c). Declare ici pour eviter de tirer
 * owl_stdlib.h complet, comme owl_i18n_set_project_source. */
extern void stdlib_telemetrie_boot(const OwlTelemetrieConfig* cfg);

/*  — si projet.owl a declare `Télémétrie = { ... Activée = Vrai }`,
 * mappe la capture compile-time vers la config moteur et arme la telemetrie
 * AVANT le top-level du projet (dependance avant orchestrateur, ). No-op
 * si aucun bloc Télémétrie, ou Activée = Faux (defaut OFF preserve). */
static void owl_boot_project_telemetrie(void) {
    bool active = false;
    int  capture = 0;
    char serveur[512] = "", service[128] = "", env[64] = "";
    char proxy[512] = "", noproxy[512] = "", ca[512] = "";
    if (!compiler_projet_telemetrie(&active, &capture,
            serveur, (int)sizeof serveur, service, (int)sizeof service,
            env, (int)sizeof env, proxy, (int)sizeof proxy,
            noproxy, (int)sizeof noproxy, ca, (int)sizeof ca))
        return;                     /* aucun bloc Télémétrie declare */
    if (!active) return;            /* Activée = Faux : defaut OFF preserve */

    OwlTelemetrieConfig cfg;
    owl_telemetrie_config_defaut(&cfg);
    snprintf(cfg.endpoint,      sizeof cfg.endpoint,      "%s", serveur);
    snprintf(cfg.service_nom,   sizeof cfg.service_nom,   "%s", service);
    snprintf(cfg.environnement, sizeof cfg.environnement, "%s", env);
    snprintf(cfg.proxy,         sizeof cfg.proxy,         "%s", proxy);
    snprintf(cfg.no_proxy,      sizeof cfg.no_proxy,      "%s", noproxy);
    snprintf(cfg.ca_path,       sizeof cfg.ca_path,       "%s", ca);
    cfg.capture = capture;      /* gate les attributs materiel (declaratif) */
    stdlib_telemetrie_boot(&cfg);
}

/* boot i18n depuis les metadonnees de projet.owl (defini dans stdlib_i18n.c).
 * Declare ici pour eviter de tirer owl_stdlib.h complet.  : pose la
 * langue source depuis un tag BCP 47 capture au compile-time. */
extern void owl_i18n_set_project_source(const char* tag);
/*  — pose la liste complete des langues declarees (tags BCP 47) pour
 * ListeLangues(), en symetrie de la source. */
extern void owl_i18n_set_project_languages(const char* const* tags, int count);

/*  — plombe le runtime i18n depuis la capture compile-time du champ
 * Langues : source (1ere langue) + liste complete. Appele aux 2 sites de boot
 * projet, juste apres le compile de projet.owl. */
static void owl_boot_project_i18n(void) {
    const char* tag = compiler_projet_boot_langue();
    if (tag) owl_i18n_set_project_source(tag);
    int n = compiler_projet_boot_langue_count();
    if (n > 0) {
        const char* tags[256];
        if (n > 256) n = 256;
        for (int i = 0; i < n; i++) tags[i] = compiler_projet_boot_langue_tag(i);
        owl_i18n_set_project_languages(tags, n);
    } else {
        owl_i18n_set_project_languages(NULL, 0);
    }
}

/*  — rend le message d'erreur « police introuvable » dans la langue
 * active, en pointant le chemin tel que declare. */
static const char* owl_boot_police_error(const char* rel) {
    return owl_error_render_lang_is_en()
        ? owl_error_render_en(E_RT_PROJET_POLICE_INTROUVABLE, "path", rel, NULL)
        : owl_error_render_fr(E_RT_PROJET_POLICE_INTROUVABLE, "path", rel, NULL);
}

/*  — charge au boot les polices declarees dans le champ Polices/Fonts
 * du bloc `est un Projet`, AVANT tout top-level (compagnons + orchestrateur).
 * Chemins relatifs a la frontiere projet (project->rootDir). Fichier absent ou
 * illisible => erreur claire pointant le chemin + echec du lancement (fail-loud,
 * coherent break-net). owl_core reste Qt-free : la verif d'existence (fopen) est
 * faite ici, independante de Qt, et le chargement reel est delegue a la native
 * PoliceCharge (resolue via vm.globals, enregistree seulement en build GUI),
 * comme owl_run_startup_window delegue a Ouvre. En build console (pas de
 * PoliceCharge), la verif d'existence suffit a garantir le fail-loud. Retourne
 * true si tout est charge, false sur la 1ere police introuvable/illisible. */
static bool owl_boot_project_fonts(const Project* project) {
    int n = compiler_projet_polices_count();
    if (n <= 0) return true;
    const char* root = (project->rootDir && project->rootDir[0])
                           ? project->rootDir : ".";

    /* Resolution unique de la native PoliceCharge (absente en build console). */
    ObjString* fnName = obj_copy_string("PoliceCharge", 12);
    vm_push(OBJ_VAL(fnName));  /* root pendant le lookup */
    Value fn;
    bool hasFn = table_get(&vm.globals, fnName, &fn);
    vm_pop();

    for (int i = 0; i < n; i++) {
        const char* rel = compiler_projet_polices_path(i);
        if (rel == NULL || rel[0] == '\0') continue;

        char abs[1024];
        snprintf(abs, sizeof(abs), "%s/%s", root, rel);

        /* Verif d'existence independante de Qt (fail-loud meme sans GUI). */
        FILE* f = owl_fopen(abs, "rb");
        if (f == NULL) {
            fprintf(stderr, "%s\n", owl_boot_police_error(rel));
            return false;
        }
        fclose(f);

        if (!hasFn) continue;  /* build console : existence verifiee, pas de GUI */

        /* Delegue le chargement reel a PoliceCharge(abs) : la native pousse son
         * resultat (nom de famille, "" si format illisible). Miroir de
         * owl_run_startup_window : callee + arg sur la pile, puis reentrant. */
        ObjString* arg = obj_copy_string(abs, (int)strlen(abs));
        vm_push(fn);
        vm_push(OBJ_VAL(arg));
        InterpretResult r = vm_call_reentrant(fn, 1);
        Value fam = (r == INTERPRET_OK) ? vm_pop() : NIL_VAL;
        bool loaded = (r == INTERPRET_OK) && IS_STRING(fam)
                      && AS_STRING(fam)->length > 0;
        if (!loaded) {
            fprintf(stderr, "%s\n", owl_boot_police_error(rel));
            return false;
        }
    }
    return true;
}

#include <ctype.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <dirent.h>

#ifdef _WIN32
#  include <direct.h>
#  define OWL_BUILD_MKDIR_ONE(p) owl_mkdir_one(p)
#  define OWL_BUILD_RMDIR_ONE(p) _rmdir(p)
#else
#  include <sys/types.h>
#  include <unistd.h>
#  define OWL_BUILD_MKDIR_ONE(p) mkdir((p), 0755)
#  define OWL_BUILD_RMDIR_ONE(p) rmdir((p))
#endif

/* mkdir -p : cree `path` et tous ses parents manquants. Utilise par
 * build_project pour materialiser le dossier de sortie JUSTE avant d'ecrire
 * l'exe, pas plus tot : ainsi un build qui echoue en amont (portail
 * de compile, compile du bundle) ne laisse aucun `exe/<target>/` vide derriere
 * lui. `is_directory` vient de project.h. */
static int build_ensure_dirs(const char* path) {
    if (is_directory(path)) return 0;
    char buf[1024];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) return -1;
    memcpy(buf, path, len + 1);
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\\') buf[i] = '/';
    }
    for (size_t i = 1; i < len; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            /* Saute les segments racine non creables : "" (slash de tete POSIX)
             * et "C:" (lettre de lecteur Windows, mkdir echoue). */
            int is_root = (buf[0] == '\0') ||
                          (buf[1] == ':' && buf[2] == '\0' &&
                           ((buf[0] >= 'A' && buf[0] <= 'Z') ||
                            (buf[0] >= 'a' && buf[0] <= 'z')));
            if (!is_root && !is_directory(buf)) {
                if (OWL_BUILD_MKDIR_ONE(buf) != 0 && !is_directory(buf)) return -1;
            }
            buf[i] = '/';
        }
    }
    if (OWL_BUILD_MKDIR_ONE(buf) != 0 && !is_directory(buf)) return -1;
    return 0;
}

/* Retire le dossier de sortie qu'on venait de materialiser pour le linker
 * quand le link echoue. `rmdir` simple REFUSE un dossier non vide :
 * si le link n'a rien produit, `exe/<target>/` (puis `exe/`) est vide et
 * disparait ; s'il contient l'exe d'un build anterieur reussi, le rmdir echoue
 * silencieusement et ne detruit RIEN. On ignore volontairement le code de
 * retour. JAMAIS de suppression recursive/forcee ici : toute la surete tient
 * au refus des dossiers non vides. */
static void build_rmdir_output_if_empty(const char* outputName) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", outputName);
    char* lastSep = NULL;
    for (char* p = buf; *p; p++) {
        if (*p == '/' || *p == '\\') lastSep = p;
    }
    if (lastSep == NULL) return;
    *lastSep = '\0';              /* buf -> .../exe/<target> */
    (void)OWL_BUILD_RMDIR_ONE(buf);
    char* parentSep = NULL;
    for (char* p = buf; *p; p++) {
        if (*p == '/' || *p == '\\') parentSep = p;
    }
    if (parentSep == NULL) return;
    *parentSep = '\0';            /* buf -> .../exe */
    (void)OWL_BUILD_RMDIR_ONE(buf);
}

/* ================================================================
 * TEARDOWN PROJET
 *
 * Fin du dispatch cache (pilier 2) : Main() n'est PLUS jamais auto-appelee.
 * Le top-level du fichier/projet lance EST le programme.
 *
 * Seul reste un teardown : Fermeture() (FR canon) ou son alias Closing()
 * (EN), event de fin de vie du PROJET, auto-appele apres l'entree — et
 * UNIQUEMENT en mode projet. En mode script pur (aucun projet.owl), aucun
 * teardown projet ; les fenetres / Etats / classes gardent leur propre
 * cycle de vie. Coloration LSP "support.function.event".
 * ================================================================ */

InterpretResult call_project_teardown(void) {
    /* Check d'existence casse+accent insensible (invariants 1 & 2). Fermeture
     * (FR canon) prend la priorite. Sinon, alias Closing (EN). */
    if (vm_global_exists("Fermeture")) {
        return vm_call_global("Fermeture");
    }
    if (vm_global_exists("Closing")) {
        return vm_call_global("Closing");
    }
    return INTERPRET_OK;
}

/*  — un ObjFunction issu de compile_in_project_split (declarations ou
 * corps) est "vide" quand il ne contient que son terminateur OP_NIL+OP_RETURN
 * (2 octets). L'executer serait un no-op fonctionnel, MAIS son OP_NIL porte le
 * termLine (derniere ligne du fichier) : le hook debug se declencherait alors
 * sur cette ligne — voire un breakpoint pose la — a un instant faux (p.ex. la
 * declFn vide de l'entree jouee en phase 1 ferait hit un breakpoint du corps
 * avant meme que le corps ne tourne). On saute donc son execution. */
static bool split_fn_is_empty(const ObjFunction* fn) {
    return fn == NULL || fn->chunk == NULL || fn->chunk->count <= 2;
}

/*  — compare deux identifiants ASCII casse-insensible. Le nom porte
 * par ObjFunction->name est deja strippe de ses accents par le scanner, donc
 * une casse-insensibilite ASCII suffit a honorer les invariants 1 & 2 sur le
 * nom du hook (Terminaison / Termination). */
static bool ident_equals_ci(const char* a, const char* b) {
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

/*  — extrait le hook de fin de vie d'un compagnon : sa PROCEDURE
 * Terminaison() (FR canon) ou Termination() (alias EN).  : cet event
 * n'existe QUE dans un bloc `est une CollectionDeProcédures` — un fichier a
 * plat qui declare une procedure de ce nom ne participe a aucun cycle de vie
 * de projet (la garde vit chez l'appelant). On la capture
 * comme ObjFunction directement dans le pool de constantes de son chunk de
 * declarations — c'est le meme objet que OP_DEFINE_GLOBAL lie au global. La
 * capture est PAR FICHIER parce que vm.globals est une table plate : deux
 * compagnons declarant chacun Terminaison() s'y ecraseraient et un
 * vm_call_global naif n'en rejouerait qu'UN. FR prioritaire sur l'alias EN
 * (meme regle que call_project_teardown pour Fermeture/Closing). */
static ObjFunction* companion_termination_hook(const ObjFunction* declFn) {
    if (declFn == NULL || declFn->chunk == NULL) return NULL;
    ObjFunction* frHook = NULL;
    ObjFunction* enHook = NULL;
    for (int i = 0; i < declFn->chunk->constants.count; i++) {
        Value v = declFn->chunk->constants.values[i];
        if (!IS_FUNCTION(v)) continue;
        ObjFunction* fn = AS_FUNCTION(v);
        if (fn->name == NULL) continue;
        if (ident_equals_ci(fn->name->chars, "Terminaison")) frHook = fn;
        else if (ident_equals_ci(fn->name->chars, "Termination")) enHook = fn;
    }
    return frHook != NULL ? frHook : enHook;
}

/* Perimetre de compilation d'un compagnon (contrat documente dans project.h).
 *
 *  — en mode projet, un compagnon PLAT (aucun bloc DSL au top-level)
 * est un script prive : invisible au projet, ni indexe, ni hydrate, ni compile.
 * En mode script, tous les voisins du dossier participent. */
bool project_companion_in_compile_scope(const Project* project, int index,
                                        int entryIndex) {
    if (index < 0 || index >= project->fileCount) return false;
    if (index == entryIndex) return false;
    if (project->files[index].isTest) return false;
    if (project->isProjectMode
        && !prescan_source_is_dsl_block_file(project->files[index].source)) {
        return false;
    }
    return true;
}

/* ================================================================
 * PUBLIC: PROJECT RUN
 * ================================================================ */

/* compileOnly : execute la PHASE 1 complete (prescan + compile de
 * tous les fichiers + exec des declarations, necessaire a la resolution de
 * type cross-fichier au compile -> parite stricte avec le demarrage de l'exe),
 * mais SAUTE la phase 2 (corps imperatifs) et le teardown. Tout compile se fait
 * en phase 1, donc ce mode detecte toutes les erreurs de compilation sans
 * executer le programme de l'utilisateur. Sert au portail de compile d'owl
 * build (build_project). */
static InterpretResult project_run_ex(Project* project, bool runTeardown,
                                      bool compileOnly) {
    int entry = project->entryIndex;
    if (entry < 0) {
        fprintf(stderr, "owl: aucun point d'entree defini\n");
        return INTERPRET_RUNTIME_ERROR;
    }

    /*  — registre des sites iImprimeEtat(IDENT) remis a zero en debut
     * de session : evite toute fuite d'un lancement au suivant (owl test joue
     * N tests dans le meme process). */
    compiler_etat_print_sites_reset();

    /* Count non-test files (excluding entry) to decide mode */
    int collectionCount = 0;
    for (int i = 0; i < project->fileCount; i++) {
        if (i == entry || project->files[i].isTest) continue;
        collectionCount++;
    }

    /* Single file mode: pas de collections cross-file, mais on fait quand
     * même un prescan du fichier d'entrée pour tracker ses globals top-level
     * et permettre la forward reference (PROCEDURE Foo qui réfère à gVar
     * déclaré plus bas dans le même fichier). Coût ~µs, gain : zéro
     * contrainte d'ordre pour l'utilisateur.
     *
     *  : le top-level EST le programme (plus d'auto-appel Main()).
     * En mode projet uniquement, on boote l'i18n depuis les metadonnees
     * compile-time de projet.owl AVANT execution, puis on appelle le teardown
     * Fermeture()/Closing() apres. */
    if (collectionCount == 0) {
        SymbolTable* symbols = symtable_create();
        prescan_file(symbols, project->files[entry].source, entry);

        /*  — parite --check : hydrate l'arite des constructeurs (+ chaine
         * super) pour que le check d'arite des membres-objets au compile voie les
         * constructeurs, et le graphe des membres-objets non-nullable pour la
         * detection de cycle (jouee apres compile, plus bas). Tables deja a zero
         * en amont (vm_init / compiler_reset_poo_state). */
        compiler_hydrate_constructor_arity_from_symbols(symbols);
        compiler_hydrate_object_members_from_symbols(symbols);

        bool entryIsProjet = is_projet_marker_name(project->files[entry].name);
        if (project->isProjectMode && entryIsProjet) {
            compiler_projet_boot_langue_reset();
        }
        ObjFunction* fn = compile_in_project(
            project->files[entry].source,
            project->files[entry].path,
            symbols,
            entry);
        if (fn == NULL) {
            symtable_destroy(symbols);
            return INTERPRET_COMPILE_ERROR;
        }
        /*  — cycle de membres-objets tous non-nullable (construction
         * genuinement infinie) : erreur compile, meme garantie qu'en --check. Le
         * compile ayant reussi (fn != NULL), aucun membre a constructeur requis
         * n'a ete rencontre : le graphe ne porte que des membres auto-instancies,
         * donc pas de faux positif. */
        if (!compiler_validate_object_member_acyclicity(-1)) {
            symtable_destroy(symbols);
            return INTERPRET_COMPILE_ERROR;
        }
        /*  — gardes compile-time de l'heritage d'Etat (circularite,
         * collisions, modele imprime nu), sur vm.etats desormais complet. */
        if (!compiler_validate_etat_inheritance()) {
            symtable_destroy(symbols);
            return INTERPRET_COMPILE_ERROR;
        }
        if (compileOnly) {
            /* Compile reussi (fn != NULL) : c'est tout ce que le portail
             * verifie. Pas d'exec, pas de boot i18n, pas de teardown. */
            symtable_destroy(symbols);
            return INTERPRET_OK;
        }
        if (project->isProjectMode && entryIsProjet) {
            owl_boot_project_i18n();
            /*  — charge les polices du projet AVANT le top-level. Un
             * chemin absent/illisible interrompt le lancement (fail-loud). */
            if (!owl_boot_project_fonts(project)) {
                symtable_destroy(symbols);
                return INTERPRET_RUNTIME_ERROR;
            }
        }
        /* Code de sortie du process (, modele projet corrige ).
         * SCRIPT (fichier lance, pas projet.owl) : son RENVOYER <entier> top-
         * level pilote l'exit code -> capture active ici. PROJET (projet.owl
         * seul) : le top-level NE porte PAS le code -> capture OFF ; c'est le
         * RENVOYER de Fermeture() (teardown, joue en dernier) qui le porte -> la
         * fenetre de capture s'ouvre autour de call_project_teardown. */
        bool entryIsProjectLaunch = project->isProjectMode && entryIsProjet;
        /*  — activation declarative de la telemetrie AVANT le top-level
         * (dependance avant orchestrateur). Branche projet mono-fichier (sans
         * collection) : symetrie du site multi-fichier plus bas. */
        if (entryIsProjectLaunch) owl_boot_project_telemetrie();
        vm.capture_exit_code = !entryIsProjectLaunch;
        InterpretResult r = vm_execute(fn);
        vm.capture_exit_code = false;
        symtable_destroy(symbols);
        if (r != INTERPRET_OK) return r;
        if (project->isProjectMode && runTeardown) {
            vm.capture_exit_code = true;
            InterpretResult tr = call_project_teardown();
            vm.capture_exit_code = false;
            /*  — auto-flush de la telemetrie au teardown du projet. */
            owl_telemetrie_flush();
            return tr;
        }
        return r;
    }

    /* ---- Multi-file mode ---- */

    /* 1. Pre-scan all non-test files for top-level declarations */
    SymbolTable* symbols = symtable_create();

    /* Register file names for qualified name resolution.
     * Le fichier d'entree n'est JAMAIS skippe meme s'il est test_*.owl :
     * `owl <test_x.owl>` doit hydrater ses globals top-level pour que les
     * voisins resolvent ses procedures (parite avec --check / owl test).
     * Les AUTRES test_*.owl voisins restent exclus (companions).
     *
     * Indexation COMPACTE (append) : fileNames[] est un tableau fixe
     * (MAX_PROJECT_FILES). is_project_file_name l'itere par VALEUR (compare le
     * nom) sur [0, fileNameCount[, jamais par cle d'indice. Indexer
     * fileNames[i] par l'indice projet GLOBAL faisait silencieusement sauter
     * l'enregistrement (garde `i < MAX_PROJECT_FILES`) des que l'indice
     * franchissait 256 : un element voisin ne resolvait alors plus comme nom de
     * fichier projet, cassant l'acces qualifie `ELEM.gVar`. L'append rend
     * l'enregistrement independant de l'indice global (miroir de testing.c). */
    for (int i = 0; i < project->fileCount; i++) {
        if (project->files[i].isTest && i != entry) continue;
        if (symbols->fileNameCount < MAX_PROJECT_FILES) {
            int slot = symbols->fileNameCount;
            size_t len = strlen(project->files[i].name);
            if (len >= 128) len = 127;
            memcpy(symbols->fileNames[slot], project->files[i].name, len);
            symbols->fileNames[slot][len] = '\0';
            symbols->fileNameCount = slot + 1;
        }
    }

    /*  — en mode projet, restreint la decouverte aux fichiers a bloc
     * DSL + l'entree. Les compagnons PLATS (scripts prives) sont exclus de
     * l'indexation ET de l'hydratation (sources[]). Mode script : pas de
     * filtre. Reset immediat apres la boucle (le gate n'est lu que par
     * prescan_file). */
    prescan_set_project_scope(project->isProjectMode, entry);
    for (int i = 0; i < project->fileCount; i++) {
        if (project->files[i].isTest && i != entry) continue;
        if (!prescan_file(symbols, project->files[i].source, i)) {
            prescan_set_project_scope(false, -1);
            symtable_destroy(symbols);
            return INTERPRET_COMPILE_ERROR;
        }
    }
    prescan_set_project_scope(false, -1);

    /* 1b. Verify interface contracts */
    if (!symtable_verify_interfaces(symbols)) {
        symtable_destroy(symbols);
        return INTERPRET_COMPILE_ERROR;
    }

    /*  — parite --check (cross-fichier) : hydrate l'arite des
     * constructeurs (+ chaine super) AVANT les compiles de phase 1 pour que le
     * check d'arite des membres-objets voie les constructeurs declares dans un
     * autre fichier, et le graphe des membres-objets non-nullable (la detection
     * de cycle tourne apres compile de tout le perimetre, cf. plus bas). Tables
     * deja a zero en amont (vm_init / compiler_reset_poo_state). */
    compiler_hydrate_constructor_arity_from_symbols(symbols);
    compiler_hydrate_object_members_from_symbols(symbols);

    InterpretResult result = INTERPRET_OK;

    /* projet.owl (marqueur bilingue FR/EN, casse-insensible) : son bloc
     * `<Ident> est un Projet` pose le global metadonnees (APP..Version)
     * consomme en cascade par les compagnons. Il doit donc etre COMPILE tot
     * (pour capturer la langue source compile-time, ). Ses metadonnees
     * (langue, theme, fenetre de demarrage...) sont materialisees en phase 1.a,
     * disponibles pour tous les compagnons.
     *
     *  : le CORPS de son bloc = le PROGRAMME d'initialisation du projet
     * (globales, deps). Il s'execute TOUJOURS (mode fichier ET projet) : quand
     * projet.owl est compagnon, son corps joue en phase 2.a (avant les autres
     * compagnons) ; quand il EST l'entree, son corps = le programme et joue en
     * DERNIER (phase 2.c). La fenetre affichee au demarrage n'est plus un
     * Ouvre() code en dur ici mais la metadonnee typee FenetreDemarrage, ouverte
     * par le lancement projet (main.c) — pas en lancement fichier-isole (F9). */
    int projetIdx = -1;
    for (int i = 0; i < project->fileCount; i++) {
        if (project->files[i].isTest) continue;
        if (is_projet_marker_name(project->files[i].name)) {
            projetIdx = i;
            break;
        }
    }

    /* ================================================================
     * Modele deux phases (, ) : materialiser TOUTES les
     * declarations statiques (entree incluse) AVANT tout code imperatif.
     * Un voisin peut ainsi ouvrir une fenetre / appeler une procedure /
     * instancier une classe declaree dans le fichier lance sans "inconnue".
     *
     * Phase 1 (interleavee compile->exec-decl) : le compilateur lit
     * vm.globals au compile pour resoudre des types cross-fichier (R1),
     * donc la declFn d'un fichier DOIT etre executee avant que le fichier
     * suivant compile. Ordre lexicographique, entree en dernier (ses
     * definitions gagnent). Phase 2 : corps imperatifs, ordre 
     * (collections, puis compagnons, puis fichier lance, puis projet.owl
     * EN DERNIER — "le programme").
     *
     * Racines GC : bodyFns garde vivants les corps des compagnons
     * (obj_array_push canon). projetBodyFn / entryBodyFn sont rootes
     * separement (ordre d'execution specifique en phase 2). rootCount =
     * nombre de vm_push persistants a depiler en sortie / sur erreur.
     * Les declFn transitoires sont push/exec/pop en LIFO local. */
    ObjArray* bodyFns = obj_new_array();
    vm_push(OBJ_VAL(bodyFns));
    /*  — hooks Terminaison()/Termination() des compagnons (un slot par
     * fichier qui en declare un), collectes dans l'ordre d'init (= ordre de
     * remplissage de bodyFns) pour un teardown en ordre INVERSE. Rootes via
     * rootCount : ils doivent survivre jusqu'au teardown (phase 3), la ou
     * vm.globals ne conserve qu'un seul homonyme. */
    ObjArray* termFns = obj_new_array();
    vm_push(OBJ_VAL(termFns));
    /*  — corps des compagnons-COLLECTION isoles de bodyFns : ils
     * initialisent les globales manglees COL$xxx + les procedures de la
     * collection (le bloc entier est classe "statement" par le split, donc son
     * init vit dans le corps, pas les declarations). Le corps de projet.owl
     * peut consommer ces symboles en nom nu ET tourne quelle que soit l'entree
     * (comportement A). On execute donc ces corps AVANT lui (phase 2.pre),
     * cohérent "dependances d'abord" (/0120), dans TOUS les chemins. */
    ObjArray* collectionBodyFns = obj_new_array();
    vm_push(OBJ_VAL(collectionBodyFns));
    int rootCount = 3;

    ObjFunction* projetBodyFn = NULL;
    ObjFunction* entryBodyFn  = NULL;

    /* ---- Phase 1.a : declarations de projet.owl EN PREMIER ----
     * (cascade metadonnees MonApp..Champ avant les compagnons, ).
     * Son corps est differe en phase 2 ; si projet.owl EST l'entree, son
     * corps = le programme et joue en dernier (phase 2.c). */
    if (projetIdx >= 0) {
        compiler_projet_boot_langue_reset();
        ObjFunction* projetDeclFn = NULL;
        if (!compile_in_project_split(
                project->files[projetIdx].source,
                project->files[projetIdx].path, symbols, projetIdx,
                &projetDeclFn, &projetBodyFn)) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return INTERPRET_COMPILE_ERROR;
        }
        /* Root immediat des 2 Obj frais avant toute nouvelle alloc.
         * projetBodyFn persistant (joue en phase 2) ; projetDeclFn transitoire
         * (jusqu'apres son exec). Aucune alloc entre le split et ces push. */
        vm_push(OBJ_VAL(projetBodyFn));
        rootCount++;
        vm_push(OBJ_VAL(projetDeclFn));

        /*  — boot i18n depuis la langue source capturee au compile,
         * AVANT tout compagnon (metadonnee introspectable, ). */
        if (project->isProjectMode) {
            owl_boot_project_i18n();
        }
        /*  — materialise le global de metadonnees (MonApp) juste
         * apres le compile : la cascade cross-fichier (MonApp..Licence lue
         * depuis un compagnon) le voit des la phase 1. projetBodyFn rooté ->
         * les Value capturees (constantes du chunk) sont vivantes. */
        if (project->isProjectMode) {
            compiler_projet_meta_materialize();
        }
        /*  — hisse les variables GLOBAL du corps du bloc Projet (nom +
         * valeur zero du type) en Phase 1 : un compagnon lance avant le corps de
         * projet.owl (Phase 2.c) resout la globale, meme si son init n'a pas
         * encore tourne. Vaut mode projet ET mode fichier (le corps projet joue
         * toujours en dernier). */
        compiler_projet_globals_materialize();

        /* Execute les declarations de projet.owl (classes, procedures,
         * enums...) pour qu'un fichier ulterieur les resolve au compile. */
        if (!split_fn_is_empty(projetDeclFn)) result = vm_execute(projetDeclFn);
        vm_pop();  /* projetDeclFn : plus utile */
        if (result != INTERPRET_OK) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return result;
        }
    }

    /* ---- Phase 1.b : declarations des compagnons ----
     * hors entree, hors projet.owl (deja traite). Chaque declFn est executee
     * immediatement (R1) ; le corps est accumule dans bodyFns pour la phase 2.
     *
     *  : l'ordre lexicographique seul plante quand un compagnon enfant
     * (cAnimal Herite de cMammifere) est nomme AVANT son parent — a la
     * materialisation, `Herite de cMammifere` ne resout pas encore le parent.
     * On collecte d'abord les compagnons dans l'ordre de decouverte (stable),
     * puis on les reordonne par profondeur d'heritage (parent avant enfant),
     * comme owl test le fait deja. Le tri est stable : les fichiers sans
     * heritage gardent leur ordre lexicographique. La phase 1.c (entree en
     * dernier, ses definitions gagnent — ) reste inchangee : l'entree
     * n'entre jamais dans cette liste. */
    int companionOrder[MAX_PROJECT_FILES];
    int companionOrderCount = 0;
    for (int i = 0; i < project->fileCount; i++) {
        if (!project_companion_in_compile_scope(project, i, entry)) continue;
        if (i == projetIdx) continue;  /* deja traite en 1.a */
        if (companionOrderCount < MAX_PROJECT_FILES) {
            companionOrder[companionOrderCount++] = i;
        }
    }
    topo_sort_companions_by_inheritance(symbols, companionOrder,
                                        companionOrderCount);

    for (int oc = 0; oc < companionOrderCount; oc++) {
        int i = companionOrder[oc];
        /*  : .path (pas .name) — messages d'erreur vers le chemin reel. */
        ObjFunction* declFn = NULL;
        ObjFunction* bodyFn = NULL;
        if (!compile_in_project_split(
                project->files[i].source,
                project->files[i].path, symbols, i, &declFn, &bodyFn)) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return INTERPRET_COMPILE_ERROR;
        }
        /* declFn transitoire rooté sur la pile (aucune alloc avant ce push) ;
         * bodyFn rooté en permanence via bodyFns (obj_array_push canon le
         * protege pendant son propre grow). */
        vm_push(OBJ_VAL(declFn));
        /*  — le flag reflete le compile qui vient de tourner (aucun
         * recompile d'ici la fin de l'iteration). Un fichier-collection voit son
         * corps route vers collectionBodyFns (execute en phase 2.pre) ; les
         * autres compagnons restent dans bodyFns (phase 2.b). bodyFn est rooté
         * par l'un ou l'autre tableau via obj_array_push canon. */
        bool fileIsCollection = compiler_file_declares_collection();
        obj_array_push(fileIsCollection ? collectionBodyFns : bodyFns,
                       OBJ_VAL(bodyFn));
        /*  — capture le hook de fin de vie eventuel de CE compagnon.
         * Le push suit companionOrder, donc termFns reste aligne sur l'ordre
         * d'init des collections, condition du teardown en ordre inverse. Le
         * hook est une constante de declFn (stack-rooted ici) et de bodyFn
         * (rooté par son tableau), donc vivant pendant l'obj_array_push (GC).
         *
         *  — capture GATEE sur la declaration d'un bloc collection
         * dans CE fichier (meme flag) : l'event de fin de vie est une surface du
         * bloc, pas une magie de nom disponible sur n'importe quel fichier. */
        ObjFunction* termHook = fileIsCollection
                              ? companion_termination_hook(declFn) : NULL;
        if (termHook != NULL) obj_array_push(termFns, OBJ_VAL(termHook));
        if (!split_fn_is_empty(declFn)) result = vm_execute(declFn);
        vm_pop();  /* declFn */
        if (result != INTERPRET_OK) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return result;
        }
    }

    /* ---- Phase 1.c : declarations du fichier d'entree EN DERNIER ----
     * (ses definitions gagnent en cas de conflit). Si l'entree EST projet.owl,
     * ses declarations ont deja ete jouees en 1.a et son corps = projetBodyFn. */
    if (projetIdx == entry) {
        entryBodyFn = projetBodyFn;
    } else {
        /*  : .path (pas .name). */
        ObjFunction* entryDeclFn = NULL;
        if (!compile_in_project_split(
                project->files[entry].source,
                project->files[entry].path, symbols, entry,
                &entryDeclFn, &entryBodyFn)) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return INTERPRET_COMPILE_ERROR;
        }
        vm_push(OBJ_VAL(entryBodyFn));   /* persistant : joue en phase 2.b */
        rootCount++;
        vm_push(OBJ_VAL(entryDeclFn));   /* transitoire */
        if (!split_fn_is_empty(entryDeclFn)) result = vm_execute(entryDeclFn);
        vm_pop();  /* entryDeclFn */
        if (result != INTERPRET_OK) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return result;
        }
    }

    /* ================================================================
     * Phase 2 — code imperatif (ordre ). Toutes les declarations
     * statiques du perimetre sont deja vivantes.
     * ================================================================ */

    /*  — gardes compile-time de l'heritage d'Etat, apres compile de
     * TOUT le perimetre (vm.etats complet, ordre de compilation indifferent).
     * Avant le portail compileOnly : attrape aussi en mode `owl build`. */
    if (!compiler_validate_etat_inheritance()) {
        while (rootCount-- > 0) vm_pop();
        symtable_destroy(symbols);
        return INTERPRET_COMPILE_ERROR;
    }

    /*  — cycle de membres-objets tous non-nullable, apres compile de
     * TOUT le perimetre (phase 1 complete). Comme les compiles ont reussi, aucun
     * membre a constructeur requis n'a survecu : le graphe ne porte que des
     * membres auto-instancies. Avant le portail compileOnly => attrape aussi en
     * `owl build`. */
    if (!compiler_validate_object_member_acyclicity(-1)) {
        while (rootCount-- > 0) vm_pop();
        symtable_destroy(symbols);
        return INTERPRET_COMPILE_ERROR;
    }

    /* Portail de compile : tout compile de phase 1 est fait. On
     * saute la phase 2 (corps imperatifs) et le teardown — on ne veut PAS
     * executer le programme, juste prouver qu'il compile. */
    if (compileOnly) {
        while (rootCount-- > 0) vm_pop();
        symtable_destroy(symbols);
        return result;
    }

    /*  — charge les polices du projet AVANT tout corps imperatif
     * (collections 2.pre, compagnons 2.a, fichier lance 2.b, projet.owl 2.c).
     * Un chemin absent/illisible interrompt le lancement (fail-loud). */
    if (project->isProjectMode && projetIdx >= 0
            && !owl_boot_project_fonts(project)) {
        while (rootCount-- > 0) vm_pop();
        symtable_destroy(symbols);
        return INTERPRET_RUNTIME_ERROR;
    }

    /* 2.pre corps des collections EN PREMIER. Elles definissent les
     * globales/procs consommees en nom nu par les compagnons (2.a), le fichier
     * lance (2.b) et le corps de projet.owl (2.c). Ordre companionOrder (= ordre
     * d'init capture par termFns, pour un teardown en ordre inverse). */
    for (int i = 0; i < collectionBodyFns->elements.count; i++) {
        ObjFunction* bodyFn = AS_FUNCTION(collectionBodyFns->elements.values[i]);
        if (split_fn_is_empty(bodyFn)) continue;
        result = vm_execute(bodyFn);
        if (result != INTERPRET_OK) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return result;
        }
    }

    /* 2.a corps des compagnons NON-collection, ordre lexicographique (bodyFns).
     * Les collections ont deja tourne en 2.pre. */
    for (int i = 0; i < bodyFns->elements.count; i++) {
        ObjFunction* bodyFn = AS_FUNCTION(bodyFns->elements.values[i]);
        if (split_fn_is_empty(bodyFn)) continue;
        result = vm_execute(bodyFn);
        if (result != INTERPRET_OK) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return result;
        }
    }

    /* 2.b corps du fichier explicitement lance (F9), SAUF s'il EST projet.owl
     * (son corps = le programme, joue en 2.c).  : "le fichier lance
     * execute toujours son propre code de niveau superieur". */
    if (projetIdx != entry && !split_fn_is_empty(entryBodyFn)) {
        /*  — le corps-programme pilote le code de sortie (RENVOYER
         * top-level). En l'absence de projet.owl (projetIdx < 0), le fichier
         * lance EST le programme : sa capture est active. Sinon (projet avec
         * F9 sur un compagnon), c'est le corps de projet.owl qui est le
         * programme (2.c) — le compagnon ne pose pas le code. */
        vm.capture_exit_code = (projetIdx < 0);
        result = vm_execute(entryBodyFn);
        vm.capture_exit_code = false;
        if (result != INTERPRET_OK) {
            while (rootCount-- > 0) vm_pop();
            symtable_destroy(symbols);
            return result;
        }
    }

    /* 2.c corps de projet.owl EN DERNIER ( : "le corps de son bloc est
     * le programme, execute en dernier, quel que soit le fichier lance"). Vaut
     * qu'il soit l'entree (owl <dossier>) OU compagnon (F9 sur un voisin) : dans
     * les deux cas il orchestre apres l'init des dependances (collections 2.pre,
     * compagnons 2.a) et apres le code propre du fichier lance (2.b).  :
     * avant, le corps projet-compagnon jouait AVANT l'entree — il mutait les
     * globales de collection que l'entree lisait ensuite (ordre incoherent). */
    /*  — activation declarative de la telemetrie : armee APRES l'init
     * des dependances (collections 2.pre, compagnons 2.a) et AVANT le top-level
     * du projet (2.c), pour que `TélémétrieEstActive()` soit deja Vrai des la
     * premiere ligne du programme, sans aucun appel natif. */
    if (projetIdx >= 0) owl_boot_project_telemetrie();

    if (projetIdx >= 0 && !split_fn_is_empty(projetBodyFn)) {
        /*  — en mode projet, le top-level de projet.owl EST le programme
         * (/) MAIS ne porte PAS le code de sortie : c'est le
         * RENVOYER de Fermeture() (teardown, phase 3, joue en dernier apres la
         * fenetre de demarrage eventuelle) qui le porte. Capture OFF ici. */
        result = vm_execute(projetBodyFn);
    }

    if (result != INTERPRET_OK) {
        while (rootCount-- > 0) vm_pop();
        symtable_destroy(symbols);
        return result;
    }

    /* 3. Teardown projet (mode projet uniquement). Ordre canon, LIFO :
     *   a. Fermeture()/Closing() du projet D'ABORD.
     *   b. PUIS les Terminaison()/Termination() des compagnons, en ordre
     *      INVERSE de leur init. bodyFns/termFns sont en ordre d'init, on
     *      parcourt donc termFns a rebours. Chaque hook est un ObjFunction
     *      distinct capturé par-fichier (vm.globals aplati ne garderait qu'un
     *      homonyme) : on le rejoue via vm_execute. termFns reste rooté
     *      (rootCount) pendant toute cette phase — le depilement vient apres. */
    /*  — fenetre de demarrage (projet lance uniquement) : elle vit ET se
     * ferme AVANT le teardown, pour que Fermeture() (qui porte le code de sortie
     * du projet) tourne EN DERNIER. owl test / serve / build ne passent pas ici
     * (runTeardown=false). La designation est un const char* du chunk (ObjString
     * GC) -> copie en buffer local AVANT owl_run_startup_window (qui alloue).
     *
     *  — gate `projetIdx == entry` : la FenetreDemarrage ne s'ouvre que
     * pour un lancement PROJET reel (entree = projet.owl : `owl <dossier>` /
     * `owl projet.owl` / Ctrl+F9, et l'exe owl-build). Un lancement FICHIER
     * (`owl <FEN>`, le F9 de l'editeur ; entree = la FEN, pas projet.owl) ouvre
     * deja la fenetre via le GO-mode auto-open (main.c, go_local_postrun) :
     * tirer EN PLUS la FenetreDemarrage du projet.owl voisin l'ouvrait deux fois
     * (ouvre #1, l'utilisateur ferme, ouvre #2). Le GO-mode est le seul
     * mecanisme en mode fichier ; la metadonnee projet reste au mode projet. */
    if (result == INTERPRET_OK && project->isProjectMode && runTeardown
        && projetIdx >= 0 && projetIdx == entry) {
        const char* sw = compiler_projet_designated_startup_window();
        if (sw != NULL && sw[0] != '\0') {
            char swName[128];
            strncpy(swName, sw, sizeof(swName) - 1);
            swName[sizeof(swName) - 1] = '\0';
            int wr = owl_run_startup_window(swName);
            /*  — tout code de paramétrage/erreur de la fenêtre PRIME et
             * devient le code de sortie du process, sans être écrasé par le
             * teardown Fermeture() : en basculant `result` hors de INTERPRET_OK
             * on saute le bloc teardown suivant (gardé par `result ==
             * INTERPRET_OK`) ET main.c renvoie 65/70 (les erreurs priment sur
             * vm.exit_code). 70 = runtime error, 65 = refus de paramétrage
             * (type avancé non supporté, `--arg` invalide, requis manquant). */
            if (wr == 70) result = INTERPRET_RUNTIME_ERROR;
            else if (wr != 0) result = INTERPRET_COMPILE_ERROR;
        }
    }

    if (result == INTERPRET_OK && project->isProjectMode && runTeardown) {
        /*  — le RENVOYER <entier> de Fermeture() porte le code de sortie
         * du projet. Capture bornee a ce seul teardown : les Terminaison() des
         * compagnons qui suivent (vm_execute, capture OFF) ne l'ecrasent pas. */
        vm.capture_exit_code = true;
        result = call_project_teardown();
        vm.capture_exit_code = false;
        for (int i = termFns->elements.count - 1;
             i >= 0 && result == INTERPRET_OK; i--) {
            result = vm_execute(AS_FUNCTION(termFns->elements.values[i]));
        }
    }

    /*  — auto-flush de la telemetrie au teardown du projet : tout
     * evenement en attente (y compris ceux poses par Fermeture()/les compagnons)
     * est draine avant la sortie. No-op si la telemetrie est inactive ; borne par
     * une deadline cote moteur, ne gele jamais le teardown. */
    if (project->isProjectMode && runTeardown) owl_telemetrie_flush();

    /* Racines persistantes (bodyFns, termFns, corps différés) plus necessaires. */
    while (rootCount-- > 0) vm_pop();

    symtable_destroy(symbols);
    return result;
}

InterpretResult project_run(Project* project) {
    return project_run_ex(project, true, false);
}

/* `owl serve` : compile TOUS les fichiers de la frontiere projet
 * (compagnons defs+corps AVANT l'entree, meme moteur que `owl <fichier>`) pour
 * qu'un ServiceREST resolve les symboles voisins (ETAT_X, procedures), puis
 * laisse la VM peuplee du routeur runtime. Le teardown de fin de vie
 * (Fermeture/Closing) est VOLONTAIREMENT saute : le serveur possede son propre
 * cycle (FinInitialisation au demarrage, Fermeture a l'arret, http_exec.c
 * ). Construit un Project ephemere depuis des tableaux paralleles —
 * les pointeurs sont empruntes (aucune copie), l'appelant garde la propriete. */
InterpretResult project_run_sources_no_teardown(
        const char* const* names, const char* const* paths,
        const char* const* sources, int count,
        int entryIndex, bool isProjectMode) {
    if (count <= 0 || entryIndex < 0 || entryIndex >= count) {
        return INTERPRET_COMPILE_ERROR;
    }
    Project project;
    project_init(&project);
    project.files = (ProjectFile*)calloc((size_t)count, sizeof(ProjectFile));
    if (project.files == NULL) return INTERPRET_COMPILE_ERROR;
    project.fileCapacity = count;
    project.fileCount    = count;
    project.entryIndex   = entryIndex;
    project.isProjectMode = isProjectMode;
    for (int i = 0; i < count; i++) {
        /* Emprunts : project_free ne libere que ce qu'il possede, or ces
         * chaines appartiennent a l'appelant. On les caste hors const et on
         * remet les pointeurs a NULL avant project_free (voir plus bas). */
        project.files[i].name   = (char*)names[i];
        project.files[i].path   = (char*)paths[i];
        project.files[i].source = (char*)sources[i];
        project.files[i].isTest = false;
    }
    InterpretResult r = project_run_ex(&project, false, false);
    /* Detache les emprunts pour que project_free ne les libere pas. */
    for (int i = 0; i < count; i++) {
        project.files[i].name = NULL;
        project.files[i].path = NULL;
        project.files[i].source = NULL;
    }
    project_free(&project);
    return r;
}

/*  — COMPILE la frontiere sans EXECUTER le top-level. Meme moteur que
 * project_run_sources_no_teardown mais en mode compileOnly : phase 1 complete
 * (prescan + compile de tous les fichiers, incluant l'enregistrement des blocs
 * `<Nom> est un ServiceREST` dans owl_service_registry), phase 2 (corps
 * imperatifs, dont le top-level de projet.owl) SAUTEE. Permet a `owl openapi`
 * de compter les services des compagnons pour situer le suffixe de l'entree
 * SANS rejouer leur top-level (Trace, I/O) — la vraie passe (run complet) ne
 * s'execute donc qu'une seule fois. Tableaux empruntes (comme la soeur). */
InterpretResult project_compile_sources_only(
        const char* const* names, const char* const* paths,
        const char* const* sources, int count,
        int entryIndex, bool isProjectMode) {
    if (count <= 0 || entryIndex < 0 || entryIndex >= count) {
        return INTERPRET_COMPILE_ERROR;
    }
    Project project;
    project_init(&project);
    project.files = (ProjectFile*)calloc((size_t)count, sizeof(ProjectFile));
    if (project.files == NULL) return INTERPRET_COMPILE_ERROR;
    project.fileCapacity = count;
    project.fileCount    = count;
    project.entryIndex   = entryIndex;
    project.isProjectMode = isProjectMode;
    for (int i = 0; i < count; i++) {
        project.files[i].name   = (char*)names[i];
        project.files[i].path   = (char*)paths[i];
        project.files[i].source = (char*)sources[i];
        project.files[i].isTest = false;
    }
    InterpretResult r = project_run_ex(&project, false, /*compileOnly=*/true);
    for (int i = 0; i < count; i++) {
        project.files[i].name = NULL;
        project.files[i].path = NULL;
        project.files[i].source = NULL;
    }
    project_free(&project);
    return r;
}

/* ================================================================
 * BUILD: GENERATE STANDALONE EXECUTABLE
 * ================================================================ */

/* `owl build` link contre les libs pre-compilees dans <owl_root>/lib/
 * (8 archives : libowl_core + 6 vendor + libxml2). La liste de sources
 * vit dans CMakeLists.txt (OWL_CORE_SRCS) — single source of truth.
 * Cf docs/internal_documentation/owl_build_architecture.md. */



/* Message "pas de projet ici" : owl-build package un projet, il faut un
 * projet.owl dans le dossier. Factorise entre le garde de frontiere (0
 * marqueur top-level) et le garde d'entree (projet.owl absent du perimetre
 * decouvert). Bilingue, forme minimale actionnable. */
static void owl_build_print_no_project(const char* dir) {
    fprintf(stderr, owl_error_render_lang_is_en()
        ? "owl build: no projet.owl in '%s'.\n"
          "  owl-build packages a project: a projet.owl file is required in the\n"
          "  directory. Minimal form:\n"
          "    MyApp is a Project\n"
          "      PROPERTIES\n"
          "        Languages = [languageEnglish]\n"
          "      END\n"
          "    END\n"
        : "owl build: aucun projet.owl dans '%s'.\n"
          "  owl-build package un projet : il faut un fichier projet.owl dans le\n"
          "  dossier. Forme minimale :\n"
          "    MonApp est un Projet\n"
          "      PROPRIETES\n"
          "        Langues = [langueFrancais]\n"
          "      FIN\n"
          "    FIN\n", dir);
}

/* ================================================================
 *  — embarquement des assets statiques dans l'exe owl-build
 *
 * Meme principe que le source embarque (blobs deflate raw -15 reinfles au
 * demarrage), applique aux fichiers des montages `FichiersStatiques`. Walk
 * recursif des dossiers montes au BUILD (chemins disque resolus au portail de
 * compile), un _sblob_N par fichier + une table _static_assets[] (prefixe URL,
 * chemin relatif forme URL, blob, tailles). L'exe produit les enregistre au
 * registre serve-time et les sert depuis la memoire (try_serve_static).
 * ================================================================ */
typedef struct {
    FILE*  out;
    const char* prefix;   /* prefixe URL du montage courant (chaine C brute) */
    int    idx;           /* index courant de blob (_sblob_N), = nb d'assets emis */
    char*  rows;          /* lignes de la table _static_assets accumulees */
    size_t rowsCap;
    size_t rowsLen;
    int    error;         /* 1 si echec IO/deflate -> abandon du build */
} StaticAssetEmit;

static void static_rows_append(StaticAssetEmit* e, const char* s) {
    size_t n = strlen(s);
    if (e->rowsLen + n + 1 > e->rowsCap) {
        size_t cap = e->rowsCap ? e->rowsCap : 1024;
        while (cap < e->rowsLen + n + 1) cap *= 2;
        e->rows = (char*)realloc(e->rows, cap);
        e->rowsCap = cap;
    }
    memcpy(e->rows + e->rowsLen, s, n + 1);
    e->rowsLen += n;
}

/* Appende un litteral chaine C echappe. Echappe " et \, et tout octet non
 * imprimable en octal a 3 chiffres (evite la voracite de \xHH). */
static void static_rows_append_cstr(StaticAssetEmit* e, const char* s) {
    static_rows_append(e, "\"");
    char tmp[8];
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') { tmp[0] = '\\'; tmp[1] = (char)c; tmp[2] = '\0'; static_rows_append(e, tmp); }
        else if (c >= 0x20 && c < 0x7f) { tmp[0] = (char)c; tmp[1] = '\0'; static_rows_append(e, tmp); }
        else { snprintf(tmp, sizeof(tmp), "\\%03o", (unsigned)c); static_rows_append(e, tmp); }
    }
    static_rows_append(e, "\"");
}

/* Walk recursif d'un dossier de montage : deflate chaque fichier en _sblob_N et
 * accumule sa ligne de table. relDir = chemin relatif (forme URL) du dossier
 * courant sous le rootDir du montage ("" a la racine). */
static void static_assets_walk(StaticAssetEmit* e, const char* diskDir,
                               const char* relDir) {
    OwlDir* d = owl_opendir(diskDir);
    if (d == NULL) return;   /* dossier absent/illisible au build : rien a embarquer */
    const char* nm;
    while (!e->error && (nm = owl_readdir(d)) != NULL) {
        if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
        char diskPath[2048];
        snprintf(diskPath, sizeof(diskPath), "%s/%s", diskDir, nm);
        char relPath[2048];
        if (relDir[0] == '\0') snprintf(relPath, sizeof(relPath), "%s", nm);
        else                   snprintf(relPath, sizeof(relPath), "%s/%s", relDir, nm);

        struct stat st;
        if (owl_stat(diskPath, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { static_assets_walk(e, diskPath, relPath); continue; }
        if (!S_ISREG(st.st_mode)) continue;

        FILE* f = owl_fopen(diskPath, "rb");
        if (f == NULL) continue;
        if (fseek(f, 0, SEEK_END) != 0) { fclose(f); continue; }
        long sz = ftell(f);
        if (sz < 0) { fclose(f); continue; }
        rewind(f);
        size_t origLen = (size_t)sz;
        unsigned char* data = (unsigned char*)malloc(origLen > 0 ? origLen : 1);
        if (data == NULL) { fclose(f); e->error = 1; break; }
        size_t rd = fread(data, 1, origLen, f);
        int ferr = ferror(f);
        fclose(f);
        if (ferr) { free(data); continue; }
        origLen = rd;

        fprintf(e->out, "static const unsigned char _sblob_%d[] = {", e->idx);
        size_t compLen = 0;
        if (origLen > 0) {
            mz_uint flags = tdefl_create_comp_flags_from_zip_params(9, -15, 0);
            void* comp = tdefl_compress_mem_to_heap(data, origLen, &compLen, flags);
            if (comp == NULL) { free(data); e->error = 1; break; }
            const unsigned char* cp = (const unsigned char*)comp;
            for (size_t b = 0; b < compLen; b++) {
                if (b % 20 == 0) fprintf(e->out, "\n    ");
                fprintf(e->out, "%u,", (unsigned)cp[b]);
            }
            free(comp);
        } else {
            /* Fichier vide : blob sentinelle, jamais inflate (origLen=0 au serve). */
            fprintf(e->out, " 0");
        }
        fprintf(e->out, "\n};\n");
        free(data);

        static_rows_append(e, "    { ");
        static_rows_append_cstr(e, e->prefix);
        static_rows_append(e, ", ");
        static_rows_append_cstr(e, relPath);
        char num[128];
        snprintf(num, sizeof(num), ", _sblob_%d, %zu, %zu },\n",
                 e->idx, compLen, origLen);
        static_rows_append(e, num);
        e->idx++;
    }
    owl_closedir(d);
}

/* Execute une ligne de commande shell (compile/link owl-build) en preservant
 * les chemins accentues. system() interprete sa commande via la code page ANSI
 * du poste (owl n'embarque pas de manifeste activeCodePage=UTF-8) : un chemin de
 * toolchain ou de projet accentue y serait relu en CP-1252 -> introuvable. Sous
 * Windows on convertit donc la commande UTF-8 en UTF-16 et on appelle _wsystem
 * (le quoting / les response files @ / l'idiome cmd.exe sont preserves tels
 * quels ; seule la frontiere d'encodage change). Hors Windows, system() est deja
 * UTF-8. Retour : code de sortie de la commande (comme system()), ou -1 si la
 * conversion UTF-16 echoue. */
static int build_run_command(const char* cmd) {
#ifdef _WIN32
    wchar_t* cmdW = owl_utf8_to_wide(cmd);
    if (!cmdW) return -1;
    int rc = _wsystem(cmdW);
    free(cmdW);
    return rc;
#else
    return system(cmd);  /* narrow-ok */
#endif
}

int build_project(const char* dir, const char* outputName,
                  const char* owlInstallRoot, const char* target) {
    /* 0. Garde de frontiere. Avant tout scan, verifier qu'il y a un
     * marqueur de projet AU TOP-LEVEL du dossier donne (pas en recursif). Sans
     * ca, un dossier qui n'est pas lui-meme une frontiere lancerait
     * le scan recursif et ramasserait a plat des marqueurs de projets etrangers
     * enfouis dans des sous-dossiers sans rapport -> faux diagnostic "deux
     * graphies ambigues". */
    bool hasFr = project_dir_has_marker(dir, "projet.owl");
    bool hasEn = project_dir_has_marker(dir, "project.owl");
    if (hasFr && hasEn) {
        /* Ambiguite LEGITIME : les deux graphies au MEME top-level. Meme sens
         * que le garde-fou de project_discover, mais correctement scope a la
         * frontiere du dossier donne (pas a un sous-arbre entier). */
        fprintf(stderr, owl_error_render_lang_is_en()
            ? "owl build: two ambiguous project markers (keep a single spelling):\n"
            : "owl build: deux marqueurs de projet ambigus (garder une seule "
              "graphie) :\n");
        fprintf(stderr, "  %s/projet.owl\n", dir);
        fprintf(stderr, "  %s/project.owl\n", dir);
        return 65;
    }
    if (!hasFr && !hasEn) {
        owl_build_print_no_project(dir);
        return 65;
    }

    /* 1. Discover project files */
    Project project;
    project_init(&project);

    if (!project_discover(&project, dir)) {
        project_free(&project);
        return 65;
    }

    /*  — l'entree d'un projet est projet.owl (son top-level = le
     * programme). `owl build` exige donc un projet.owl. */
    int buildEntry = -1;
    for (int i = 0; i < project.fileCount; i++) {
        if (project.files[i].isTest) continue;
        if (is_projet_marker_name(project.files[i].name)) {
            buildEntry = i;
            break;
        }
    }
    if (buildEntry < 0) {
        owl_build_print_no_project(dir);
        project_free(&project);
        return 65;
    }

    /* 1bis. Portail de compile (, etendu UI ). owl-build ne
     * package AUCUN bytecode : la source OWL n'est compilee qu'au demarrage de
     * l'exe produit. Sans ce garde, un projet qui ne compile pas donne quand
     * meme un .exe mort-ne (exit 0, erreur visible seulement au lancement). On
     * compile-check ici, dans le registre console d'owl-build : meme chemin de
     * compile que le demarrage de l'exe (project_run phase 1), sans executer le
     * programme. Le registre console annonce desormais les natives UI + Etats/PDF
     * (stdlib_ui_defs.c / stdlib_pdf_defs.c, Qt-free) -> parite stricte du verdict
     * avec l'exe GUI produit. Erreurs -> diagnostics compilateur sur stderr (deja
     * emis par le compile) + exit 65, aucun bundle genere, aucun exe, aucune ligne
     * `-> path` (build_main n'imprime `-> path` que si build_project rend 0). */
    /*  — un projet qui declare un ServiceREST doit etre package en
     * SERVEUR (main de montage serve : bind + boucle accept), pas en programme
     * run-once (qui sortirait aussitot le top-level fini). La detection reutilise
     * le registre compile-time de services peuple par le portail de compile
     * ci-dessous (le meme que lit `owl serve`). Capte AVANT compiler_reset_poo_state. */
    bool declaresService = false;
    /*  — projet fenetre : le bloc `est un Projet` designe une
     * FenetreDemarrage. Meme signal que l'ouverture de fenetre. Non
     * vide => appli GUI -> exe lie en sous-systeme windows (pas de console au
     * double-clic). Capture dans le portail de compile, AVANT vm_free (la
     * designation est un const char* du chunk, invalide apres liberation du
     * tas). Un projet serveur (ServiceREST) reste console meme s'il designe une
     * FenetreDemarrage : son main de montage garde sa sortie (logs + erreurs de
     * demarrage sur stdout/stderr) -> exclusion `&& !declaresService`. */
    bool projetIsGui = false;
    /*  — montages statiques captures DANS le portail, AVANT
     * compiler_reset_poo_state (qui vide le registre runtime) : l'embarquement
     * des assets (plus bas) walk ces dossiers disque resolus au compile. */
    int    capMountCount  = 0;
    char** capMountPrefix = NULL;
    char** capMountRoot   = NULL;
    /*  — ressources projet declarees (nom de fichier + chemin relatif),
     * capturees dans le MEME portail. Niveau PROJET : non gardees par
     * declaresService (l'embarquement vaut pour tout exe produit, GUI/console/
     * serveur). Lues depuis les globals compile avant compiler_reset_poo_state. */
    int    capResCount    = 0;
    char** capResName     = NULL;
    char** capResRelpath  = NULL;
    {
        /* project_discover laisse entryIndex=-1 ; le programme = le top-level de
         * projet.owl (meme choix que le bundle genere, _entryIndex). */
        project.entryIndex = buildEntry;
        vm_init();  /* peuple le registre console (natives UI+PDF incluses) */
        InterpretResult chk = project_run_ex(&project, false, /*compileOnly=*/true);
        /* Le portail compile toute la frontiere en phase 1 : les blocs
         * `<Nom> est un ServiceREST` ont peuple owl_service_registry. Non vide =>
         * projet serveur. Registre encore vivant (reset plus bas). */
        declaresService = (owl_service_registry_count() > 0);
        const char* startupWin = compiler_projet_designated_startup_window();
        projetIsGui = (startupWin != NULL && startupWin[0] != '\0') && !declaresService;
        /*  — capture les montages statiques (prefixe + dossier disque
         * resolu) tant que le registre runtime est vivant : compiler_reset_poo_state
         * ci-dessous le vide. Copie profonde (les chaines du registre sont liberees
         * au reset). */
        if (declaresService) {
            int mc = owl_service_static_mount_count();
            if (mc > 0) {
                capMountPrefix = (char**)malloc(sizeof(char*) * (size_t)mc);
                capMountRoot   = (char**)malloc(sizeof(char*) * (size_t)mc);
                for (int mi = 0; mi < mc; mi++) {
                    const OwlServiceStaticMount* m = owl_service_static_mount_at(mi);
                    if (m == NULL) continue;
                    capMountPrefix[capMountCount] = safe_strdup(m->urlPrefix);
                    capMountRoot[capMountCount]   = safe_strdup(m->rootDir);
                    capMountCount++;
                }
            }
        }
        /*  — capture les ressources projet tant que les globals compile
         * sont vivants (compiler_reset_poo_state ci-dessous les remet a zero). */
        {
            int rc = compiler_projet_ressources_count();
            if (rc > 0) {
                capResName    = (char**)malloc(sizeof(char*) * (size_t)rc);
                capResRelpath = (char**)malloc(sizeof(char*) * (size_t)rc);
                for (int ri = 0; ri < rc; ri++) {
                    const char* nm = compiler_projet_ressources_name(ri);
                    const char* pp = compiler_projet_ressources_path(ri);
                    if (nm == NULL || pp == NULL) continue;
                    capResName[capResCount]    = safe_strdup(nm);
                    capResRelpath[capResCount] = safe_strdup(pp);
                    capResCount++;
                }
            }
        }
        vm_free();
        compiler_reset_poo_state();  /* libere le registre compile-time du portail */
        /* Portail limite aux erreurs de COMPILATION (scope du ticket : "projet
         * qui ne compile pas"). Les diagnostics sont deja emis sur stderr par le
         * compilateur. Une erreur runtime de phase 1 (init de declaration) n'est
         * PAS bloquee ici : elle peut dependre de l'environnement d'execution
         * (absent au build) et sort du scope de ce garde. */
        if (chk == INTERPRET_COMPILE_ERROR) {
            fprintf(stderr, owl_error_render_lang_is_en()
                ? "owl build: the project does not compile, no executable generated.\n"
                : "owl build: le projet ne compile pas, aucun executable genere.\n");
            project_free(&project);
            return 65;
        }
    }

    /* 2. Generate _owl_bundle.c */
    const char* bundlePath = "_owl_bundle.c";
    FILE* out = owl_fopen(bundlePath, "w");
    if (out == NULL) {
        fprintf(stderr, owl_error_render_lang_is_en()
                ? "owl build: cannot create '%s': %s\n"
                : "owl build: creation de '%s' impossible : %s\n",
                bundlePath, strerror(errno));
        project_free(&project);
        return 65;
    }

    /* Count non-test files */
    int buildCount = 0;
    for (int i = 0; i < project.fileCount; i++) {
        if (!project.files[i].isTest) buildCount++;
    }

    fprintf(out, "/* Auto-generated by owl build -- do not edit. */\n");
    fprintf(out, "#include \"common.h\"\n");
    fprintf(out, "#include \"vm.h\"\n");
    fprintf(out, "#include \"project.h\"\n");
    fprintf(out, "#include \"object.h\"\n");
    fprintf(out, "#include \"table.h\"\n");
    /* owl_set_warnings_suppressed : le main genere silence totalement les
     * warnings du recompile de demarrage (source deja validee au packaging). */
    fprintf(out, "#include \"compiler.h\"\n");
    fprintf(out, "#include <stdlib.h>\n");
    fprintf(out, "#include <string.h>\n");
    /*  — projet serveur : le main de montage appelle l'API serve
     * (prepare/demarre/attend/libere). Le header est copié dans include/owl/
     * par owl_distrib (self-contained : stdbool/stddef/stdio). */
    if (declaresService) {
        fprintf(out, "#include \"owl_serve.h\"\n");
    }
    fprintf(out, "\n");

    /* File names (kept clear so error messages stay useful) */
    fprintf(out, "static const char* _names[] = {\n");
    for (int i = 0; i < project.fileCount; i++) {
        if (project.files[i].isTest) continue;
        fprintf(out, "    \"%s\",\n", project.files[i].name);
    }
    fprintf(out, "    NULL\n};\n\n");

    /* Index de l'entree (projet.owl) dans le tableau _names filtre (hors
     * tests).  : le top-level de projet.owl est le programme. */
    int bundleEntryFiltered = 0;
    for (int i = 0; i < buildEntry; i++) {
        if (!project.files[i].isTest) bundleEntryFiltered++;
    }
    fprintf(out, "static const int _entryIndex = %d;\n\n", bundleEntryFiltered);

    /* Source files emitted as raw-deflate blobs (no zlib header), NOT plain C
     * strings. Purpose : keep the .owl text out of `strings` output. The
     * compression alone defeats the trivial `strings` scrape while staying
     * heuristic-clean — the generated main just reuses tinfl (already linked in
     * every produced exe for the compression natives) to inflate each blob back
     * to source at startup. There is NO decryption step to reuse.
     *
     * DELIBERATELY plain deflate : NO XOR, NO cipher, NO key. A static XOR pack
     * was tried once (see git history) and tripped Windows Defender heuristics
     * because a decrypt-at-runtime pattern reads as a malware signature. Without
     * a code-signing certificate nothing covers that false positive, so do NOT
     * re-introduce XOR or any cipher here : it buys obscurity we cannot afford.
     * Deflate is a mundane operation that already powers legitimate features. */
    {
        /* Accumule les arrays _blob_lens / _orig_lens en texte pendant qu'on
         * emet les blobs, puis on les ecrit apres. */
        char* lensBuf = NULL; size_t lensCap = 0, lensLen = 0;
        char* origsBuf = NULL; size_t origsCap = 0, origsLen = 0;
        int fileIdx = 0;
        for (int i = 0; i < project.fileCount; i++) {
            if (project.files[i].isTest) continue;
            const char* src = project.files[i].source;
            size_t srcLen = strlen(src);
            mz_uint flags = tdefl_create_comp_flags_from_zip_params(9, -15, 0);
            size_t compLen = 0;
            void* comp = tdefl_compress_mem_to_heap(src, srcLen, &compLen, flags);
            if (comp == NULL) {
                fprintf(stderr, owl_error_render_lang_is_en()
                        ? "owl build: deflate failed for '%s'\n"
                        : "owl build: echec deflate pour '%s'\n",
                        project.files[i].name);
                free(lensBuf); free(origsBuf);
                fclose(out);
                project_free(&project);
                return 65;
            }
            fprintf(out, "static const unsigned char _blob_%d[] = {", fileIdx);
            const unsigned char* cp = (const unsigned char*)comp;
            for (size_t b = 0; b < compLen; b++) {
                if (b % 20 == 0) fprintf(out, "\n    ");
                fprintf(out, "%u,", (unsigned)cp[b]);
            }
            fprintf(out, "\n};\n");
            free(comp);

            /* append len entries (grow buffers as needed) */
            char tmp[64];
            int n1 = snprintf(tmp, sizeof(tmp), "%s%zu", fileIdx ? ", " : "", compLen);
            if (lensLen + (size_t)n1 + 1 > lensCap) {
                lensCap = (lensCap ? lensCap * 2 : 256) + (size_t)n1;
                lensBuf = realloc(lensBuf, lensCap);
            }
            memcpy(lensBuf + lensLen, tmp, (size_t)n1 + 1); lensLen += (size_t)n1;

            int n2 = snprintf(tmp, sizeof(tmp), "%s%zu", fileIdx ? ", " : "", srcLen);
            if (origsLen + (size_t)n2 + 1 > origsCap) {
                origsCap = (origsCap ? origsCap * 2 : 256) + (size_t)n2;
                origsBuf = realloc(origsBuf, origsCap);
            }
            memcpy(origsBuf + origsLen, tmp, (size_t)n2 + 1); origsLen += (size_t)n2;

            fileIdx++;
        }
        fprintf(out, "\nstatic const unsigned char* const _blobs[] = {\n    ");
        for (int k = 0; k < fileIdx; k++) fprintf(out, "_blob_%d, ", k);
        fprintf(out, "NULL\n};\n");
        fprintf(out, "static const unsigned int _blob_lens[] = { %s };\n",
                lensBuf ? lensBuf : "");
        fprintf(out, "static const unsigned int _orig_lens[] = { %s };\n\n",
                origsBuf ? origsBuf : "");
        free(lensBuf);
        free(origsBuf);
    }

    /*  — assets statiques embarques (exe serveur uniquement). Walk des
     * montages captures : un _sblob_N deflate par fichier + une table
     * _static_assets[]. Toujours emise (avec une ligne sentinelle) pour que le
     * helper d'enregistrement compile meme sans asset. */
    if (declaresService) {
        StaticAssetEmit em;
        memset(&em, 0, sizeof(em));
        em.out = out;
        for (int mi = 0; mi < capMountCount && !em.error; mi++) {
            em.prefix = capMountPrefix[mi];
            static_assets_walk(&em, capMountRoot[mi], "");
        }
        if (em.error) {
            fprintf(stderr, owl_error_render_lang_is_en()
                    ? "owl build: failed to embed static assets\n"
                    : "owl build: echec de l'embarquement des assets statiques\n");
            free(em.rows);
            for (int mi = 0; mi < capMountCount; mi++) { free(capMountPrefix[mi]); free(capMountRoot[mi]); }
            free(capMountPrefix); free(capMountRoot);
            fclose(out);
            project_free(&project);
            return 65;
        }
        fprintf(out,
            "static const struct { const char* prefix; const char* relpath;"
            " const unsigned char* blob; unsigned compLen; unsigned origLen; }"
            " _static_assets[] = {\n%s    { 0, 0, 0, 0, 0 }\n};\n",
            em.rows ? em.rows : "");
        fprintf(out, "static const int _static_asset_count = %d;\n\n", em.idx);
        /* Helper d'enregistrement serve-time (appele par le main de montage). */
        fprintf(out,
            "extern void owl_service_static_embedded_add(const char* urlPrefix,\n"
            "    const char* relpath, const unsigned char* deflated,\n"
            "    unsigned compLen, unsigned origLen);\n"
            "static void _register_static_assets(void) {\n"
            "    for (int i = 0; i < _static_asset_count; i++) {\n"
            "        owl_service_static_embedded_add(_static_assets[i].prefix,\n"
            "            _static_assets[i].relpath, _static_assets[i].blob,\n"
            "            _static_assets[i].compLen, _static_assets[i].origLen);\n"
            "    }\n"
            "}\n\n");
        free(em.rows);
    }
    for (int mi = 0; mi < capMountCount; mi++) { free(capMountPrefix[mi]); free(capMountRoot[mi]); }
    free(capMountPrefix); free(capMountRoot);

    /*  LOT 2 — ressources projet embarquees (TOUT exe produit, pas
     * seulement serveur). Un _rblob_N deflate par ressource declaree + une table
     * _project_resources[] (nom de fichier, blob, tailles) enregistree au
     * demarrage via owl_resource_embedded_add. Chemin PARALLELE aux assets HTTP :
     * cle = nom de fichier (cle canon des natives *Ressource). La table est
     * toujours emise (sentinelle) pour que le helper compile meme sans ressource.
     * Le contenu est lu sur disque relativement a la frontiere projet (`dir`). */
    {
        StaticAssetEmit rem;
        memset(&rem, 0, sizeof(rem));
        rem.out = out;
        for (int ri = 0; ri < capResCount && !rem.error; ri++) {
            char diskPath[2048];
            snprintf(diskPath, sizeof(diskPath), "%s/%s", dir, capResRelpath[ri]);
            FILE* rf = owl_fopen(diskPath, "rb");
            if (rf == NULL) {
                fprintf(stderr, owl_error_render_lang_is_en()
                    ? "owl build: cannot read declared resource '%s'\n"
                    : "owl build: lecture de la ressource declaree '%s' impossible\n",
                    diskPath);
                rem.error = 1; break;
            }
            if (fseek(rf, 0, SEEK_END) != 0) { fclose(rf); rem.error = 1; break; }
            long sz = ftell(rf);
            if (sz < 0) { fclose(rf); rem.error = 1; break; }
            rewind(rf);
            size_t origLen = (size_t)sz;
            unsigned char* data = (unsigned char*)malloc(origLen > 0 ? origLen : 1);
            if (data == NULL) { fclose(rf); rem.error = 1; break; }
            size_t rd = fread(data, 1, origLen, rf);
            int ferr = ferror(rf);
            fclose(rf);
            if (ferr) { free(data); rem.error = 1; break; }
            origLen = rd;

            fprintf(out, "static const unsigned char _rblob_%d[] = {", rem.idx);
            size_t compLen = 0;
            if (origLen > 0) {
                mz_uint flags = tdefl_create_comp_flags_from_zip_params(9, -15, 0);
                void* comp = tdefl_compress_mem_to_heap(data, origLen, &compLen, flags);
                if (comp == NULL) { free(data); rem.error = 1; break; }
                const unsigned char* cp = (const unsigned char*)comp;
                for (size_t b = 0; b < compLen; b++) {
                    if (b % 20 == 0) fprintf(out, "\n    ");
                    fprintf(out, "%u,", (unsigned)cp[b]);
                }
                free(comp);
            } else {
                /* Ressource vide : blob sentinelle, jamais inflate (origLen=0). */
                fprintf(out, " 0");
            }
            fprintf(out, "\n};\n");
            free(data);

            static_rows_append(&rem, "    { ");
            static_rows_append_cstr(&rem, capResName[ri]);
            char num[128];
            snprintf(num, sizeof(num), ", _rblob_%d, %zu, %zu },\n",
                     rem.idx, compLen, origLen);
            static_rows_append(&rem, num);
            rem.idx++;
        }
        if (rem.error) {
            fprintf(stderr, owl_error_render_lang_is_en()
                    ? "owl build: failed to embed project resources\n"
                    : "owl build: echec de l'embarquement des ressources projet\n");
            free(rem.rows);
            for (int ri = 0; ri < capResCount; ri++) { free(capResName[ri]); free(capResRelpath[ri]); }
            free(capResName); free(capResRelpath);
            fclose(out);
            project_free(&project);
            return 65;
        }
        fprintf(out,
            "static const struct { const char* nom; const unsigned char* blob;"
            " unsigned compLen; unsigned origLen; }"
            " _project_resources[] = {\n%s    { 0, 0, 0, 0 }\n};\n",
            rem.rows ? rem.rows : "");
        fprintf(out, "static const int _project_resource_count = %d;\n\n", rem.idx);
        /* Helper d'enregistrement au demarrage (appele par le main genere). */
        fprintf(out,
            "extern void owl_resource_embedded_add(const char* nom,\n"
            "    const unsigned char* deflated, unsigned compLen, unsigned origLen);\n"
            "static void _register_project_resources(void) {\n"
            "    for (int i = 0; i < _project_resource_count; i++) {\n"
            "        owl_resource_embedded_add(_project_resources[i].nom,\n"
            "            _project_resources[i].blob,\n"
            "            _project_resources[i].compLen, _project_resources[i].origLen);\n"
            "    }\n"
            "}\n\n");
        free(rem.rows);
    }
    for (int ri = 0; ri < capResCount; ri++) { free(capResName[ri]); free(capResRelpath[ri]); }
    free(capResName); free(capResRelpath);

    /* tinfl est fourni par miniz, deja linke dans tout exe produit (natives de
     * compression). On forward-declare le seul symbole requis plutot que
     * d'inclure miniz.h, absent de include/owl (ou compile le bundle). */
    fprintf(out,
        "extern void *tinfl_decompress_mem_to_heap(const void *pSrc_buf,\n"
        "    size_t src_buf_len, size_t *pOut_len, int flags);\n\n");

    /* Chrome console de l'exe produit :
     *  - owl_force_utf8_console (platform.c, lie dans tout exe produit) : la
     *    console affiche correctement les accents des messages de demarrage.
     *  - owl_set_warnings_suppressed : les avertissements du compilateur emis
     *    pendant le recompile de demarrage (la source est deja compile-checkee
     *    au packaging) sont totalement silencieux (garantie dure, independante
     *    de toute capacite de buffer), pas de pollution de la console du
     *    client. Les ERREURS, elles, continuent de sortir sur stderr et
     *    stoppent le demarrage. */
    fprintf(out,
        "void owl_force_utf8_console(void);\n\n");

    /*  — la fenetre de demarrage (projet GUI) est ouverte DANS
     * project_run (owl_core), avant le teardown Fermeture() : le main genere ne
     * l'ouvre plus et n'a donc plus besoin de forward-declarer
     * owl_run_startup_window. Les setters de ligne de commande restent requis. */
    if (!declaresService) {
        /*  — l'exe applicatif recoit sa ligne de commande via ces deux
         * setters, appeles dans le main genere avant project_run (voir plus
         * bas). Symetrie avec main.c (mode `owl <projet> args...`) ; forward-
         * declares ici comme les voisines plutot que via #include. Les deux
         * symboles vivent dans owl_core (stdlib_console.c / startup_window.c),
         * deja linke dans tout exe produit. Non emis en mode serveur : l'exe
         * service a son propre contrat CLI (--port/--bind). */
        fprintf(out,
            "void stdlib_console_set_script_args(int argc, char** argv);\n"
            "void owl_startup_set_cli_args(int argc, char** argv);\n\n");
    }

    /*  — projet fenetre lie en sous-systeme windows : rattache la
     * console parente si l'exe est lance depuis un terminal, pour que Trace
     * (printf) reste visible. Lancement par double-clic : no-op (pas de console
     * parente), Trace tombe dans le vide (comportement GUI voulu). Vit dans
     * owl_core (Win32-garde, no-op ailleurs) ; forward-declaree comme ses
     * voisines. Emise uniquement en build GUI : un exe console a deja sa
     * console. */
    if (projetIsGui) {
        fprintf(out,
            "void owl_attach_parent_console_if_any(void);\n\n");
    }

    if (declaresService) {
        /*  — main de montage SERVEUR. Le projet declare un ServiceREST :
         * au lieu d'un project_run() one-shot (qui finirait le top-level et
         * sortirait sans servir), on nourrit les sources embarquees (inflatees) au
         * montage serve — exactement comme `owl serve` : owl_serve_prepare_projet
         * (compile + bind SYNCHRONE) -> owl_serve_demarre (executeur owning-VM sur
         * SON thread + pool de transport) -> owl_serve_attend (bloque jusqu'a
         * Ctrl-C). Le main NE fait AUCUN vm_init : la VM est possedee par le thread
         * executeur du montage (, VM mono-thread). Config a l'EXECUTION
         * de l'exe produit : `<exe> [--port N] [--bind ADR]`, build
         * une fois / deploie partout. Defauts surs 127.0.0.1:8080 (localhost) ;
         * --bind 0.0.0.0 ouvre explicitement au reseau. */
        fprintf(out,
            "extern void owl_tcp_server_installe_arret(void);\n\n"
            "static void _serve_usage(const char* exe, FILE* o) {\n"
            "    fprintf(o, \"Usage: %%s [--port N] [--bind ADR]\\n\", exe);\n"
            "    fprintf(o, \"\\n\");\n"
            "    fprintf(o, \"Starts the REST service. All options are optional.\\n\");\n"
            "    fprintf(o, \"\\n\");\n"
            "    fprintf(o, \"  --port N      Port to listen on (default: 8080).\\n\");\n"
            "    fprintf(o, \"  --bind ADR    Address to bind (default: 127.0.0.1).\\n\");\n"
            "    fprintf(o, \"                Use --bind 0.0.0.0 to accept connections from the network.\\n\");\n"
            "    fprintf(o, \"  -h, --help    Show this help and exit.\\n\");\n"
            "    fprintf(o, \"\\n\");\n"
            "    fprintf(o, \"Press Ctrl-C to stop the server.\\n\");\n"
            "}\n"
            "static int _serve_parse_port(const char* s, int* out) {\n"
            "    if (s == NULL || *s == '\\0') return 0;\n"
            "    char* end = NULL;\n"
            "    long v = strtol(s, &end, 10);\n"
            "    if (end == s || *end != '\\0') return 0;\n"
            "    if (v < 1 || v > 65535) return 0;\n"
            "    *out = (int)v;\n"
            "    return 1;\n"
            "}\n\n"
            "int main(int argc, char* argv[]) {\n"
            "    owl_force_utf8_console();\n"
            "    const char* bind_adr = \"127.0.0.1\";\n"
            "    int port = 8080;\n"
            "    for (int ai = 1; ai < argc; ai++) {\n"
            "        const char* a = argv[ai];\n"
            "        if (strcmp(a, \"-h\") == 0 || strcmp(a, \"--help\") == 0) {\n"
            "            _serve_usage(argv[0], stdout);\n"
            "            return 0;\n"
            "        } else if (strcmp(a, \"--port\") == 0) {\n"
            "            if (ai + 1 >= argc) {\n"
            "                fprintf(stderr, \"%%s: --port requires a value\\n\", argv[0]);\n"
            "                _serve_usage(argv[0], stderr);\n"
            "                return 2;\n"
            "            }\n"
            "            if (!_serve_parse_port(argv[++ai], &port)) {\n"
            "                fprintf(stderr, \"%%s: invalid port '%%s' (expected 1..65535)\\n\", argv[0], argv[ai]);\n"
            "                return 2;\n"
            "            }\n"
            "        } else if (strncmp(a, \"--port=\", 7) == 0) {\n"
            "            if (!_serve_parse_port(a + 7, &port)) {\n"
            "                fprintf(stderr, \"%%s: invalid port '%%s' (expected 1..65535)\\n\", argv[0], a + 7);\n"
            "                return 2;\n"
            "            }\n"
            "        } else if (strcmp(a, \"--bind\") == 0) {\n"
            "            if (ai + 1 >= argc) {\n"
            "                fprintf(stderr, \"%%s: --bind requires a value\\n\", argv[0]);\n"
            "                _serve_usage(argv[0], stderr);\n"
            "                return 2;\n"
            "            }\n"
            "            bind_adr = argv[++ai];\n"
            "        } else if (strncmp(a, \"--bind=\", 7) == 0) {\n"
            "            bind_adr = a + 7;\n"
            "        } else {\n"
            "            fprintf(stderr, \"%%s: unknown argument '%%s'\\n\", argv[0], a);\n"
            "            _serve_usage(argv[0], stderr);\n"
            "            return 2;\n"
            "        }\n"
            "    }\n"
            "    int count = 0;\n"
            "    while (_names[count]) count++;\n"
            "    const char** sources = (const char**)malloc(sizeof(char*) * (size_t)count);\n"
            "    if (sources == NULL) {\n"
            "        fprintf(stderr, \"owl: out of memory\\n\");\n"
            "        return 70;\n"
            "    }\n"
            "    for (int i = 0; i < count; i++) {\n"
            "        size_t outLen = 0;\n"
            "        void* plain = tinfl_decompress_mem_to_heap(_blobs[i],\n"
            "            (size_t)_blob_lens[i], &outLen, 0 /* raw deflate */);\n"
            "        if (plain == NULL || outLen != (size_t)_orig_lens[i]) {\n"
            "            fprintf(stderr, \"owl: corrupted bundle (inflate failed)\\n\");\n"
            "            free(plain);\n"
            "            return 70;\n"
            "        }\n"
            "        char* s = (char*)malloc(outLen + 1);\n"
            "        memcpy(s, plain, outLen);\n"
            "        s[outLen] = '\\0';\n"
            "        free(plain);\n"
            "        sources[i] = s;\n"
            "    }\n"
            "    OwlServeProjet projet;\n"
            "    projet.noms = _names;\n"
            "    projet.chemins = _names;\n"
            "    projet.sources = sources;\n"
            "    projet.nb = count;\n"
            "    projet.entree = _entryIndex;\n"
            "    projet.mode_projet = 1;\n"
            "    OwlServeOptions opts;\n"
            "    opts.bind_adr = bind_adr;\n"
            "    opts.port = port;\n"
            "    char err[256];\n"
            "    err[0] = '\\0';\n"
            "    owl_set_warnings_suppressed(1);\n"
            "    OwlServeMontage* m = owl_serve_prepare_projet(&projet, &opts, err, sizeof(err));\n"
            "    if (m == NULL) {\n"
            "        fprintf(stderr, \"%%s\\n\", err[0] ? err : \"owl: server mount failed\");\n"
            "        return 1;\n"
            "    }\n"
            /*  — assets statiques servis depuis la memoire (deploiement
             * mono-exe). Enregistres APRES la compile de montage (qui a peuple les
             * montages disque) et AVANT l'acceptation des connexions. */
            "    _register_static_assets();\n"
            "    _register_project_resources();\n"
            "    owl_tcp_server_installe_arret();\n"
            "    if (!owl_serve_demarre(m, 0, stdout)) {\n"
            "        fprintf(stderr, \"owl: server start failed\\n\");\n"
            "        owl_serve_libere(m);\n"
            "        return 1;\n"
            "    }\n"
            "    owl_serve_attend(m);\n"
            "    owl_serve_libere(m);\n"
            "    return 0;\n"
            "}\n");
    } else {
        fprintf(out,
            "int main(int argc, char* argv[]) {\n");
        /*  — build GUI (sous-systeme windows) : rattache la console
         * parente au tout debut, avant tout output, pour router Trace vers le
         * terminal lanceur le cas echeant. Non emise en build console. */
        if (projetIsGui) {
            fprintf(out,
            "    owl_attach_parent_console_if_any();\n");
        }
        /*  — l'exe applicatif strippe son seul argv[0] (nom de l'exe) :
         * tout le reste EST la ligne de commande de l'app (pas de nom de fichier
         * a sauter comme en mode `owl <projet>`). D'ou argc-1/argv+1, alors que
         * main.c fait argc-2/argv+2. Pose AVANT project_run pour que
         * LigneCommande() voie les mots des le top-level du projet. */
        fprintf(out,
            "    stdlib_console_set_script_args(argc - 1, argv + 1);\n"
            "    owl_startup_set_cli_args(argc - 1, argv + 1);\n"
            "    owl_force_utf8_console();\n"
            "    vm_init();\n"
            "    _register_project_resources();\n"
            "    Project project;\n"
            "    project_init(&project);\n"
            "    project.rootDir = strdup(\".\");\n"
            "    int count = 0;\n"
            "    while (_names[count]) count++;\n"
            "    project.files = (ProjectFile*)malloc(sizeof(ProjectFile) * count);\n"
            "    project.fileCapacity = count;\n"
            "    project.fileCount = count;\n"
            "    for (int i = 0; i < count; i++) {\n"
            "        project.files[i].name = strdup(_names[i]);\n"
            "        project.files[i].path = strdup(_names[i]);\n"
            "        size_t outLen = 0;\n"
            "        void* plain = tinfl_decompress_mem_to_heap(_blobs[i],\n"
            "            (size_t)_blob_lens[i], &outLen, 0 /* raw deflate */);\n"
            "        if (plain == NULL || outLen != (size_t)_orig_lens[i]) {\n"
            "            fprintf(stderr, \"owl: corrupted bundle (inflate failed)\\n\");\n"
            "            free(plain);\n"
            "            return 70;\n"
            "        }\n"
            "        char* s = (char*)malloc(outLen + 1);\n"
            "        memcpy(s, plain, outLen);\n"
            "        s[outLen] = '\\0';\n"
            "        free(plain);\n"
            "        project.files[i].source = s;\n"
            "        project.files[i].isTest = 0;\n"
            "    }\n"
            "    project.entryIndex = _entryIndex;\n"
            "    project.isProjectMode = true;\n"
            "    owl_set_warnings_suppressed(1);\n"
            "    InterpretResult result = project_run(&project);\n"
            /*  — la FenetreDemarrage est desormais ouverte ET fermee
             * DANS project_run (avant le teardown Fermeture()), identique a
             * owl.exe : plus d'ouverture ici. Le code de sortie = vm.exit_code
             * (RENVOYER de Fermeture() pour un projet), pose pendant project_run ;
             * une erreur compile/runtime prime. */
            "    int renvoyerExit = (result == INTERPRET_OK) ? vm.exit_code : 0;\n"
            "    project_free(&project);\n"
            "    int rc = 0;\n"
            "    if (result == INTERPRET_COMPILE_ERROR) rc = 65;\n"
            "    else if (result == INTERPRET_RUNTIME_ERROR) rc = 70;\n"
            "    else rc = renvoyerExit;\n"
            "    vm_free();\n"
            "    return rc;\n"
            "}\n");
    }

    fclose(out);

    /* Le source embarque est toujours compresse (deflate, cf. generation du
     * bundle ci-dessus) — message unique et honnete. */
    printf(owl_error_render_lang_is_en()
        ? "owl build: %d file(s) bundled (compressed source)\n"
        : "owl build: %d fichier(s) empaquete(s) (source compressee)\n", buildCount);

    /* 3. Build link command — full GUI (Qt6 statique + plugins).
     * Lit lib/owl_link_gui.cfg genere au build OWL par
     * scripts/extract_link_spec.py. Decision Phase B : tout binaire produit
     * par owl-build est GUI par defaut (mode console-only = owl-cli, dev). */
    char* owlRoot = safe_strdup(owlInstallRoot);
    size_t rL = strlen(owlRoot);
    /* Target par defaut = host. */
    const char* effTarget = target;
    if (effTarget == NULL || *effTarget == '\0') {
#ifdef _WIN32
        effTarget = "windows-x86_64";
#elif defined(__APPLE__)
        effTarget = "macos-x86_64";
#else
        effTarget = "linux-x86_64";
#endif
    }
    size_t tL = strlen(effTarget);
    char* incDir = malloc(rL + 32);
    char* libDir = malloc(rL + tL + 32);
    char* cfgPath = malloc(rL + tL + 64);
    sprintf(incDir, "%s/include/owl", owlRoot);
    sprintf(libDir, "%s/lib/%s",         owlRoot, effTarget);
    sprintf(cfgPath, "%s/lib/%s/owl_link_gui.cfg", owlRoot, effTarget);

    /* Localise zig vendore (Phase B.4). Cherche vendor/zig/<host>/zig
     * a partir de owlRoot (dev = <repo>/build/, release = <install>/).
     * Fallback : gcc/c++ via PATH (compatible avec le mode pre-Phase-B). */
#ifdef _WIN32
    const char* zigHost = "x86_64-windows";
    const char* zigExeName = "zig.exe";
#elif defined(__APPLE__)
    const char* zigHost = (sizeof(void*) == 8) ? "aarch64-macos" : "x86_64-macos";
    const char* zigExeName = "zig";
#else
    const char* zigHost = "x86_64-linux";
    const char* zigExeName = "zig";
#endif
    char zigBin[1024]; zigBin[0] = '\0';
    {
        char probe[1024];
        const char* candidates[] = {
            "%s/zig/%s/%s",               /* dist install : <owl-build>/zig/<host>/ */
            "%s/../vendor/zig/%s/%s",     /* dev : <repo>/build/, vendor at ../ */
            "%s/vendor/zig/%s/%s",        /* layout alternatif : <install>/vendor/zig/ */
            NULL
        };
        for (int i = 0; candidates[i]; i++) {
            snprintf(probe, sizeof(probe), candidates[i], owlRoot, zigHost, zigExeName);
            if (file_exists(probe)) {
                snprintf(zigBin, sizeof(zigBin), "%s", probe);
                break;
            }
        }
    }
    /* useZig ON par defaut si le binaire zig est trouve. Permet a la
     * distribution dist/owl-build-<host>/ de fonctionner sans env var.
     * Forcer OFF via OWL_USE_ZIG=0 pour fallback gcc/c++ via PATH (utile
     * pour debug). */
    const char* useZigEnv = owl_getenv("OWL_USE_ZIG");
    bool useZig = (zigBin[0] != '\0');
    if (useZigEnv && strcmp(useZigEnv, "0") == 0) useZig = false;
#ifdef _WIN32
    /* cmd.exe ne tolere pas les chemins mixtes / + \, ni les paths cites
     * commencant par '"' (system() les corrompt). Resolu en path absolu
     * canonique via _fullpath (resoud les '..'), avec backslashes. */
    if (useZig) {
        char fullpath[1024];
        if (owl_fullpath(fullpath, zigBin, sizeof(fullpath)) == 0) {
            snprintf(zigBin, sizeof(zigBin), "%s", fullpath);
        }
        for (char* p = zigBin; *p; p++) if (*p == '/') *p = '\\';
    }
#endif
    if (useZig) {
        printf("owl build: toolchain = zig cc (%s)\n", zigBin);
    } else if (zigBin[0] != '\0') {
        printf(owl_error_render_lang_is_en()
               ? "owl build: toolchain = gcc/c++ via PATH (zig available "
                 "but OWL_USE_ZIG!=1, default until Qt6 is rebuilt under "
                 "zig cc)\n"
               : "owl build: toolchain = gcc/c++ via PATH (zig dispo "
                 "mais OWL_USE_ZIG!=1, par defaut tant que Qt6 n'est pas "
                 "rebuilde sous zig cc)\n");
    } else {
        printf(owl_error_render_lang_is_en()
               ? "owl build: toolchain = gcc/c++ via PATH (zig not vendored)\n"
               : "owl build: toolchain = gcc/c++ via PATH (zig non vendore)\n");
    }

    /* Lit owl_link_gui.cfg : un fichier key=value. */
    char* link_flags = NULL;
    char* objects = NULL;
    char* libs_rel = NULL;
    char* libs_abs = NULL;
    char* libs_names = NULL;
    char* qt6_root_default = NULL;
    char* duckdb_root_default = NULL;
    char* llama_root_default = NULL;
    char* tesseract_root_default = NULL;
    {
        FILE* cf = owl_fopen(cfgPath, "r");
        if (cf == NULL) {
            fprintf(stderr, owl_error_render_lang_is_en()
                ? "owl build: cannot read %s : %s\n"
                : "owl build: lecture de %s impossible : %s\n",
                cfgPath, strerror(errno));
            fprintf(stderr, owl_error_render_lang_is_en()
                ? "  This file is generated when OWL is built.\n"
                : "  Le fichier est genere au build OWL.\n");
            free(owlRoot); free(incDir); free(libDir); free(cfgPath);
            return 65;
        }
        char buf[16384];
        while (fgets(buf, sizeof(buf), cf)) {
            if (buf[0] == '#' || buf[0] == '\n') continue;
            char* eq = strchr(buf, '=');
            if (!eq) continue;
            *eq = '\0';
            char* val = eq + 1;
            size_t vlen = strlen(val);
            /* Strip trailing \r\n et \n (cfg generes en CRLF cote Windows). */
            while (vlen > 0 && (val[vlen-1] == '\n' || val[vlen-1] == '\r')) {
                val[--vlen] = '\0';
            }
            char** field = NULL;
            if      (strcmp(buf, "LINK_FLAGS") == 0)       field = &link_flags;
            else if (strcmp(buf, "OBJECTS")    == 0)       field = &objects;
            else if (strcmp(buf, "LIBS_REL")   == 0)       field = &libs_rel;
            else if (strcmp(buf, "LIBS_ABS")   == 0)       field = &libs_abs;
            else if (strcmp(buf, "LIBS_NAMES") == 0)       field = &libs_names;
            else if (strcmp(buf, "QT6_ROOT_DEFAULT") == 0) field = &qt6_root_default;
            else if (strcmp(buf, "DUCKDB_ROOT_DEFAULT") == 0) field = &duckdb_root_default;
            else if (strcmp(buf, "LLAMA_ROOT_DEFAULT") == 0) field = &llama_root_default;
            else if (strcmp(buf, "TESSERACT_ROOT_DEFAULT") == 0) field = &tesseract_root_default;
            if (field) *field = safe_strdup(val);
        }
        fclose(cf);
    }

    /* B.5 : resout @QT6_ROOT@ / @DUCKDB_ROOT@ / @LLAMA_ROOT@ / @TESSERACT_ROOT@
     * dans OBJECTS/LIBS_ABS. Chaque root, par priorite :
     *   1. OWL_<NAME>_ROOT_<TARGET> env (ex OWL_QT6_ROOT_WINDOWS_X86_64)
     *   2. OWL_<NAME>_ROOT env (toutes plateformes)
     *   3. <owlRoot>/<subdir>/<target>/ (layout d'extraction du mega)
     *   4. <NAME>_ROOT_DEFAULT du cfg (mode dev = path absolu d'origine)
     * DuckDB + llama + Tesseract sont stages par package_dist et relocalises ici :
     * sans ca leurs .a seraient references par le chemin d'arbre de build
     * (owl-build casse hors machine de build). */
    {
        struct { const char* ph; const char* name; const char* subdir; const char* def; char root[1024]; } roots[] = {
            { "@QT6_ROOT@",       "QT6",       "qt6",       qt6_root_default,       { 0 } },
            { "@DUCKDB_ROOT@",    "DUCKDB",    "duckdb",    duckdb_root_default,    { 0 } },
            { "@LLAMA_ROOT@",     "LLAMA",     "llama",     llama_root_default,     { 0 } },
            { "@TESSERACT_ROOT@", "TESSERACT", "tesseract", tesseract_root_default, { 0 } },
        };
        int nroots = (int)(sizeof(roots) / sizeof(roots[0]));
        for (int ri = 0; ri < nroots; ri++) {
            char envVar[96];
            snprintf(envVar, sizeof(envVar), "OWL_%s_ROOT_%s", roots[ri].name, effTarget);
            for (char* p = envVar; *p; p++) { if (*p == '-') *p = '_'; *p = (char)toupper((unsigned char)*p); }
            char envGenName[64];
            snprintf(envGenName, sizeof(envGenName), "OWL_%s_ROOT", roots[ri].name);
            /* owl_getenv rend un buffer statique partage : ne jamais tenir deux
             * resultats a la fois. On consomme envSpec avant de lire envGen. */
            const char* envSpec = owl_getenv(envVar);
            const char* envGen  = (envSpec && *envSpec) ? NULL : owl_getenv(envGenName);
            if (envSpec && *envSpec) {
                snprintf(roots[ri].root, sizeof(roots[ri].root), "%s", envSpec);
            } else if (envGen && *envGen) {
                snprintf(roots[ri].root, sizeof(roots[ri].root), "%s", envGen);
            } else {
                char probe[1024];
                snprintf(probe, sizeof(probe), "%s/%s/%s", owlRoot, roots[ri].subdir, effTarget);
                if (is_directory(probe)) {
                    snprintf(roots[ri].root, sizeof(roots[ri].root), "%s", probe);
                } else if (roots[ri].def && *roots[ri].def) {
                    snprintf(roots[ri].root, sizeof(roots[ri].root), "%s", roots[ri].def);
                }
            }
            if (roots[ri].root[0]) printf("owl build: %s_root = %s\n", roots[ri].subdir, roots[ri].root);
        }
        /* Substitue les placeholders dans objects + libs_abs (un seul scan). */
        char** ptrs[] = { &objects, &libs_abs };
        for (int fi = 0; fi < 2; fi++) {
            const char* src = *ptrs[fi];
            if (!src) continue;
            size_t outCap = strlen(src) * 6 + 1024;
            char* out = malloc(outCap);
            if (!out) continue;
            size_t oi = 0;
            const char* p = src;
            while (*p && oi + 1 < outCap) {
                int matched = 0;
                for (int ri = 0; ri < nroots; ri++) {
                    size_t phl = strlen(roots[ri].ph);
                    if (strncmp(p, roots[ri].ph, phl) == 0) {
                        size_t rl = strlen(roots[ri].root);
                        if (oi + rl < outCap) { memcpy(out + oi, roots[ri].root, rl); oi += rl; }
                        p += phl;
                        matched = 1;
                        break;
                    }
                }
                if (!matched) out[oi++] = *p++;
            }
            out[oi] = '\0';
            free(*ptrs[fi]);
            *ptrs[fi] = out;
        }
    }

    /* Convertit le target triple OWL en target zig.
     * Linux : musl-static. Les libs OWL + Qt6 + deps sont bâties en
     * x86_64-linux-musl (binaire autonome, zéro dépendance glibc) ; le target
     * du bundle DOIT matcher cet ABI, sinon link cassé (mélange glibc/musl).
     * Le cfg linux porte lui aussi -target x86_64-linux-musl dans LINK_FLAGS. */
    char zigTarget[64];
    if (strstr(effTarget, "windows")) {
        snprintf(zigTarget, sizeof(zigTarget), "x86_64-windows-gnu");
    } else if (strstr(effTarget, "macos")) {
        if (strstr(effTarget, "aarch64")) {
            snprintf(zigTarget, sizeof(zigTarget), "aarch64-macos-none");
        } else {
            snprintf(zigTarget, sizeof(zigTarget), "x86_64-macos-none");
        }
    } else {
        snprintf(zigTarget, sizeof(zigTarget), "x86_64-linux-musl");
    }

    /* Etape A : compile le bundle.c en .obj. zig cc en mode C ou gcc
     * via PATH selon useZig. Le link ulterieur via c++ se fera sur le
     * .obj C qui a des symboles non-mangled, compatibles avec les .a
     * OWL en C. */
    const char* bundleObj = "_owl_bundle.c.obj";
    char compileCmd[2048];
    if (useZig) {
#ifdef _WIN32
        snprintf(compileCmd, sizeof(compileCmd),
            "\"\"%s\" cc -target %s -std=gnu99 -O2 -fno-strict-aliasing -DLIBXML_STATIC "
            "-I\"%s\" -c \"%s\" -o \"%s\"\"",
            zigBin, zigTarget, incDir, bundlePath, bundleObj);
#else
        snprintf(compileCmd, sizeof(compileCmd),
            "\"%s\" cc -target %s -std=gnu99 -O2 -fno-strict-aliasing -DLIBXML_STATIC "
            "-I\"%s\" -c \"%s\" -o \"%s\"",
            zigBin, zigTarget, incDir, bundlePath, bundleObj);
#endif
    } else {
        snprintf(compileCmd, sizeof(compileCmd),
            "gcc -std=gnu99 -O2 -fno-strict-aliasing -DLIBXML_STATIC "
            "-I\"%s\" -c \"%s\" -o \"%s\"",
            incDir, bundlePath, bundleObj);
    }
    printf(owl_error_render_lang_is_en()
        ? "owl build: compiling bundle...\n"
        : "owl build: compilation du bundle...\n");
    int rcCompile = build_run_command(compileCmd);
    if (rcCompile != 0) {
        fprintf(stderr, owl_error_render_lang_is_en()
            ? "owl build: bundle compile failed (exit %d)\n"
            : "owl build: echec de compilation du bundle (code %d)\n", rcCompile);
        free(owlRoot); free(incDir); free(libDir); free(cfgPath);
        free(link_flags); free(objects); free(libs_rel); free(libs_abs); free(libs_names); free(qt6_root_default); free(duckdb_root_default); free(llama_root_default); free(tesseract_root_default);
        return 65;
    }

    /* Etape B : link le bundle.obj + tout le reste via c++ (Qt6 statique
     * exige libstdc++). Response file (cmd.exe 8KB limit). */
    const char* rspPath = "_owl_build.rsp";
    FILE* rsp = owl_fopen(rspPath, "w");
    if (rsp == NULL) {
        fprintf(stderr, owl_error_render_lang_is_en()
            ? "owl build: cannot create response file: %s\n"
            : "owl build: creation du fichier reponse impossible : %s\n", strerror(errno));
        free(owlRoot); free(incDir); free(libDir); free(cfgPath);
        return 65;
    }

    /* Le .obj du bundle vient en premier. */
    fprintf(rsp, "\"%s\"\n", bundleObj);

    /* Si zig : ajoute -L vendor/zig/winapi_stubs pour les libs Windows
     * (synchronization, runtimeobject) absentes du sysroot zig. */
    if (useZig) {
        char stubsDir[1024];
        const char* candidates2[] = {
            "%s/zig/winapi_stubs",         /* dist install */
            "%s/../vendor/zig/winapi_stubs", /* dev */
            "%s/vendor/zig/winapi_stubs",
            NULL
        };
        for (int i = 0; candidates2[i]; i++) {
            snprintf(stubsDir, sizeof(stubsDir), candidates2[i], owlRoot);
            if (is_directory(stubsDir)) {
                fprintf(rsp, "-L\"%s\"\n", stubsDir);
                break;
            }
        }
    }

    /* Sur Linux target, lld zig est strict sur les .so undefined symbols
     * (libxcb-cursor.so refere des symboles non resolus). Tolere via
     * --allow-shlib-undefined. */
    if (strstr(effTarget, "linux")) {
        fprintf(rsp, "-Wl,--allow-shlib-undefined\n");
    }

    /* LINK_FLAGS du .cfg (-static -static-libgcc -static-libstdc++ ...).
     * Si zig (lld), traduit -Wl,-subsystem,X -> -Wl,--subsystem,X (lld
     * syntax vs GNU ld). */
    if (link_flags) {
        /*  — projet fenetre : bascule le sous-systeme console (herite de
         * owl.exe, l'outil CLI) en windows pour que le double-clic n'ouvre pas de
         * console residuelle. "console" et "windows" font 7 caracteres : remplace
         * en place. La traduction lld plus bas (-Wl,-subsystem,X ->
         * -Wl,--subsystem,X) s'applique ensuite sans changement. Projet non
         * fenetre (CLI / ServiceREST) : rien ne change, reste console. */
        if (projetIsGui) {
            char* p = strstr(link_flags, "-Wl,-subsystem,console");
            if (p != NULL) memcpy(p + strlen("-Wl,-subsystem,"), "windows", 7);
        }
        if (useZig) {
            char* p = link_flags;
            while ((p = strstr(p, "-Wl,-subsystem,")) != NULL) {
                /* Insere un '-' apres le 'l,' pour transformer en
                 * '-Wl,--subsystem,'. Methode in-place : on shift d'un
                 * caractere. */
                char buf[8192];
                size_t prefix_len = (size_t)(p - link_flags) + 4; /* "-Wl," */
                size_t link_flags_len = strlen(link_flags);
                if (prefix_len + (link_flags_len - prefix_len) + 1 < sizeof(buf)) {
                    memcpy(buf, link_flags, prefix_len);
                    buf[prefix_len] = '-';
                    strcpy(buf + prefix_len + 1, link_flags + prefix_len);
                    free(link_flags);
                    link_flags = safe_strdup(buf);
                    p = link_flags + prefix_len + 1;
                } else {
                    break;
                }
            }
        }
        fprintf(rsp, "%s\n", link_flags);
    }

    /* Plugin .obj precompiles (Qt6 statique : QWindowsIntegrationPlugin
     * etc., qrc resources). */
    if (objects) fprintf(rsp, "%s\n", objects);

    /* Libs OWL (relatives a libDir) : libowl_runtime_gui.a en tete +
     * owl_core + vendor. Préfixe par -L<libDir> et utilise les noms tels
     * quels (ld trouve via -L). */
    fprintf(rsp, "-L\"%s\"\n", libDir);
    if (libs_rel) {
        /* Wrap dans --start-group/--end-group pour resoudre les deps
         * croisees (owl_runtime_gui <-> owl_core, libxml2 internes). */
        fprintf(rsp, "-Wl,--start-group ");
        char* tok = strtok(libs_rel, " \t");
        while (tok) {
            /* Convertit libowl_X.a en -lowl_X (le -L<libDir> resout). */
            const char* base = tok;
            const char* slash = strrchr(tok, '/');
            if (slash) base = slash + 1;
            const char* bslash = strrchr(base, '\\');
            if (bslash) base = bslash + 1;
            if (strncmp(base, "lib", 3) == 0) {
                /* libNAME.a -> -lNAME */
                char nm[256];
                size_t baselen = strlen(base);
                if (baselen > 5 && strcmp(base + baselen - 2, ".a") == 0) {
                    size_t nmlen = baselen - 5;
                    if (nmlen >= sizeof(nm)) nmlen = sizeof(nm) - 1;
                    memcpy(nm, base + 3, nmlen);
                    nm[nmlen] = '\0';
                    fprintf(rsp, "-l%s ", nm);
                } else {
                    fprintf(rsp, "\"%s\" ", tok);
                }
            } else {
                fprintf(rsp, "\"%s\" ", tok);
            }
            tok = strtok(NULL, " \t");
        }
        fprintf(rsp, "-Wl,--end-group\n");
    }

    /* Libs absolues (Qt6, etc.). */
    if (libs_abs) {
        char* tok = strtok(libs_abs, " \t");
        while (tok) {
            fprintf(rsp, "\"%s\" ", tok);
            tok = strtok(NULL, " \t");
        }
        fprintf(rsp, "\n");
    }

    /* Libs system (-lm, -lbcrypt, Win API). */
    if (libs_names) fprintf(rsp, "%s\n", libs_names);

    fprintf(rsp, "-o \"%s\"\n", outputName);
    fclose(rsp);

    /*  — materialise le dossier de sortie MAINTENANT, juste avant que le
     * linker n'y ecrive l'exe. On a passe le portail de compile et la compile du
     * bundle : le dossier n'est cree que pour un build qui va reellement
     * produire un binaire. Un echec en amont n'aura laisse aucun `exe/<target>/`
     * vide. Le link ecrit directement dans `outputName` (-o), donc son dossier
     * parent doit exister a cet instant. */
    {
        char outDirBuf[1024];
        snprintf(outDirBuf, sizeof(outDirBuf), "%s", outputName);
        char* lastSep = NULL;
        for (char* p = outDirBuf; *p; p++) {
            if (*p == '/' || *p == '\\') lastSep = p;
        }
        if (lastSep != NULL) {
            *lastSep = '\0';
            if (build_ensure_dirs(outDirBuf) != 0) {
                fprintf(stderr, owl_error_render_lang_is_en()
                    ? "owl build: cannot create output directory '%s'\n"
                    : "owl build: creation du dossier de sortie impossible : '%s'\n",
                    outDirBuf);
                owl_remove(rspPath);
                free(owlRoot); free(incDir); free(libDir); free(cfgPath);
                free(link_flags); free(objects); free(libs_rel); free(libs_abs); free(libs_names); free(qt6_root_default); free(duckdb_root_default); free(llama_root_default); free(tesseract_root_default);
                project_free(&project);
                return 65;
            }
        }
    }

    /* 4. Lance c++ (link). Qt6 = C++, donc on lie via c++ pour avoir
     * libstdc++ statique. zig c++ -target <X> ou c++ via PATH.
     * -Wno-nullability-completeness : les en-tetes libc++ embarques par zig
     * (clang) crachent des centaines de warnings "pointer is missing a
     * nullability type specifier" quand les headers C++ (string, thread...)
     * sont tires. Benins, headers systeme, ils noient la console utilisateur.
     * On muselle ce seul diagnostic (pas -w global : les vrais warnings du
     * code restent visibles). Branche zig uniquement (le c++ systeme du
     * fallback n'est pas concerne). */
    char gccCmd[2048];
    if (useZig) {
#ifdef _WIN32
        snprintf(gccCmd, sizeof(gccCmd), "\"\"%s\" c++ -Wno-nullability-completeness -target %s @%s\"",
                 zigBin, zigTarget, rspPath);
#else
        snprintf(gccCmd, sizeof(gccCmd), "\"%s\" c++ -Wno-nullability-completeness -target %s @%s",
                 zigBin, zigTarget, rspPath);
#endif
    } else {
        snprintf(gccCmd, sizeof(gccCmd), "c++ @%s", rspPath);
    }
    printf(owl_error_render_lang_is_en()
        ? "owl build: compiling...\n"
        : "owl build: compilation...\n");
    int rc = build_run_command(gccCmd);

    /* 5. Cleanup (skip si OWL_KEEP_BUILD pour debug) */
    if (!owl_getenv("OWL_KEEP_BUILD")) {
        owl_remove(bundlePath);
        owl_remove(bundleObj);
        owl_remove(rspPath);
    }
    free(owlRoot); free(incDir); free(libDir); free(cfgPath);
    free(link_flags); free(objects); free(libs_rel); free(libs_abs); free(libs_names); free(qt6_root_default); free(duckdb_root_default); free(llama_root_default); free(tesseract_root_default);
    project_free(&project);

    if (rc != 0) {
        fprintf(stderr, owl_error_render_lang_is_en()
            ? "owl build: c++ failed (exit code %d)\n"
            : "owl build: echec de c++ (code de sortie %d)\n", rc);
        /* Le link n'a produit aucun exe : retire le dossier de sortie vide
         * qu'on avait materialise pour le linker, sans jamais toucher un
         * dossier non vide (build anterieur). */
        build_rmdir_output_if_empty(outputName);
        return 65;
    }

    printf(owl_error_render_lang_is_en()
        ? "owl build: %s created\n"
        : "owl build: %s cree\n", outputName);
    return 0;
}
