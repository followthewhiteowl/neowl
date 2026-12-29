// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* stdlib_telemetrie.c — Surface langage de la telemetrie applicative.
 *
 * Expose au code OWL le pilotage de la telemetrie : un type de configuration
 * (TelemetrieParametres), un OwlEnum de portee (Capture) et six natives de
 * cycle de vie. Le moteur d'export OTLP/HTTP+JSON (owl_telemetrie.c, )
 * et le seam d'auto-capture de la VM (vm_set_telemetrie_hooks, ) sont
 * les deux briques branchees ici ; ce fichier n'est que la colle langage.
 *
 * Divergence canon assumee : OWL ne reproduit PAS les natives
 * Telemetrie* liees a l'editeur graphique d'origine. On fournit a la place
 * une API OWL-native de forme OpenTelemetry (endpoint OTLP, attributs ressource,
 * portee de capture combinable), portable et decouplee de tout IDE.
 *
 * Modele d'activation : un drapeau module (g_tel_active) est la source de
 * verite de EstActive(). Active() arme les hooks VM + demarre le thread
 * exporteur ; Desactive() les retire + stoppe le thread (cout nul au repos,
 * contrat « zero thread quand inactif » du moteur). Configure() mappe un
 * TelemetrieParametres vers la config plate du moteur et (re)initialise.
 * L'activation declarative par projet.owl (champ Telemetrie du bloc
 * `est un Projet`, ) reutilise la meme mecanique via
 * stdlib_telemetrie_boot, appelee par project_run avant le top-level.
 */

#include "owl_stdlib.h"
#include "owl_registry.h"
#include "owl_errors.h"
#include "vm.h"
#include "object.h"
#include "value.h"
#include "table.h"
#include "common.h"            /* OWL_VERSION */
#include "owl_telemetrie.h"

#include <string.h>
#include <stdio.h>

/* ================================================================
 * Etat module.
 *
 * g_tel_cfg stage la config appliquee au moteur ; g_tel_active reflete
 * l'etat observable par EstActive() ; g_tel_user_id retient l'identite
 * opt-in posee par IdentifieUtilisateur pour la reappliquer a chaque init.
 * ================================================================ */
static bool               g_tel_active = false;
static OwlTelemetrieConfig g_tel_cfg;
static char               g_tel_user_id[128] = "";

/* ================================================================
 * Enum Capture — portee des donnees collectees (drapeaux combinables).
 * Les bits OWL_CAPTURE_* sont definis dans owl_telemetrie.h (source de verite
 * partagee avec le moteur).
 * ================================================================ */

static const char* const CAPTURE_VALUES[] = {
    "tempsTraitements", "anomalies", "mat\xc3\xa9riel" /* matériel */, NULL
};
static const OwlEnum E_Capture = {
    .name       = "Capture",
    .nameAscii  = NULL,
    .nameEN     = "Capture",
    .category   = "T\xc3\xa9l\xc3\xa9m\xc3\xa9trie",
    .descFR     = "Portee des donnees collectees par la telemetrie, drapeaux combinables : temps des traitements, anomalies, materiel.",
    .descEN     = "Scope of the data collected by telemetry, combinable flags: treatment times, anomalies, hardware.",
    .values     = CAPTURE_VALUES,
    .combinable = true,
};

static const OwlEnum* const TELEMETRIE_ENUMS[] = { &E_Capture };

static const OwlConstDef TELEMETRIE_CONSTS[] = {
    { .name = "tempsTraitements", .category = "T\xc3\xa9l\xc3\xa9m\xc3\xa9trie",
      .value = INTEGER_VAL(OWL_CAPTURE_TEMPS), .nameEN = "treatmentTimes",
      .descFR = "Capture la duree d'execution des procedures (histogramme + compteur d'appels).",
      .descEN = "Captures the execution time of procedures (histogram + call counter)." },
    { .name = "anomalies", .category = "T\xc3\xa9l\xc3\xa9m\xc3\xa9trie",
      .value = INTEGER_VAL(OWL_CAPTURE_ANOMALIES), .nameEN = "anomalies",
      .descFR = "Capture les anomalies d'execution (erreurs runtime) comme metrique.",
      .descEN = "Captures runtime anomalies (runtime errors) as a metric." },
    { .name = "mat\xc3\xa9riel" /* matériel */, .category = "T\xc3\xa9l\xc3\xa9m\xc3\xa9trie",
      .value = INTEGER_VAL(OWL_CAPTURE_MATERIEL), .nameEN = "hardware",
      .descFR = "Capture les attributs materiels de la machine hote.",
      .descEN = "Captures hardware attributes of the host machine." },
    { NULL, NULL, INTEGER_VAL(0), NULL, NULL, NULL }
};

/* ================================================================
 * Type TelemetrieParametres — configuration declarable.
 * ================================================================ */
#define TEL_TYPE_CANON "T\xc3\xa9l\xc3\xa9m\xc3\xa9trieParam\xc3\xa8tres" /* TélémétrieParamètres */

static const OwlField FIELDS_telemetrieParametres[] = {
    {"Serveur",       NULL,        "cha\xc3\xaene", "\"\"",
       "adresse du collecteur OTLP (base, ex. \"https://otel.hote:4318\")",
       "OTLP collector address (base, e.g. \"https://otel.host:4318\")", .nameEN = "Server"},
    {"Service",       NULL,        "cha\xc3\xaene", "\"\"",
       "nom du service rapporte (attribut ressource service.name)",
       "reported service name (service.name resource attribute)", .nameEN = "Service"},
    {"Environnement", NULL,        "cha\xc3\xaene", "\"\"",
       "environnement de deploiement (attribut ressource deployment.environment)",
       "deployment environment (deployment.environment resource attribute)", .nameEN = "Environment"},
    {"Capture",       NULL,        "entier",       "0",
       "portee des donnees collectees (combinaison de constantes Capture)",
       "scope of the collected data (combination of Capture constants)",
       .allowedBase = &E_Capture, .nameEN = "Capture"},
    {"Activee",       "Activ\xc3\xa9" "e" /* Activée */, "bool\xc3\xa9" "en", "Faux",
       "etat souhaite au demarrage (Faux par defaut ; l'activation reelle passe par TelemetrieActive)",
       "desired state at startup (False by default; actual activation goes through TelemetryEnable)", .nameEN = "Enabled"},
    {"Proxy",         NULL,        "cha\xc3\xaene", "\"\"",
       "proxy explicite pour l'envoi (vide = variables d'environnement)",
       "explicit proxy for sending (empty = environment variables)", .nameEN = "Proxy"},
    {"SansProxy",     NULL,        "cha\xc3\xaene", "\"\"",
       "exclusions de proxy explicites (vide = variables d'environnement)",
       "explicit proxy exclusions (empty = environment variables)", .nameEN = "NoProxy"},
    {"CertificatCA",  NULL,        "cha\xc3\xaene", "\"\"",
       "chemin d'un fichier PEM d'autorite de certification pour valider le collecteur en TLS (vide = autorites publiques)",
       "path to a PEM certificate-authority file to validate the collector over TLS (empty = public authorities)", .nameEN = "CACertificate"},
    {0}
};

static const OwlTypeDef TELEMETRIE_TYPES[] = {
    { .canonical      = TEL_TYPE_CANON,
      .canonicalAscii = "TelemetrieParametres",
      .aliases        = NULL,
      .category       = "T\xc3\xa9l\xc3\xa9m\xc3\xa9trie",
      .descFR         = "Parametres de la telemetrie applicative : collecteur, service, environnement, portee de capture, proxy et certificat. Passe a TelemetrieConfigure.",
      .descEN         = "Application telemetry settings: collector, service, environment, capture scope, proxy and certificate. Passed to TelemetryConfigure.",
      .fields         = FIELDS_telemetrieParametres,
      .nameEN         = "TelemetrySettings",
      .genre          = OWL_GENRE_M },   /* les paramètres */
};

static ObjInstance* build_telemetrieParametres_template(void) {
    ObjString* name = obj_copy_string(TEL_TYPE_CANON, (int)strlen(TEL_TYPE_CANON));
    vm_push(OBJ_VAL(name));
    ObjInstance* tpl = obj_new_instance(name);
    vm_pop();

    inst_field_set_str (tpl, "Serveur",       "");
    inst_field_set_str (tpl, "Service",       "");
    inst_field_set_str (tpl, "Environnement", "");
    inst_field_set_int (tpl, "Capture",       0);
    inst_field_set_bool(tpl, "Activee",       false);
    inst_field_set_str (tpl, "Proxy",         "");
    inst_field_set_str (tpl, "SansProxy",     "");
    inst_field_set_str (tpl, "CertificatCA",  "");
    return tpl;
}

/* ================================================================
 * Lecture d'un champ texte de l'instance TelemetrieParametres.
 * ================================================================ */
static const char* tel_str(ObjInstance* inst, const char* champ) {
    Value v;
    ObjString* k = obj_copy_string(champ, (int)strlen(champ));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&inst->fields, k, &v);
    vm_pop();
    if (!ok || !IS_STRING(v)) return "";
    return AS_CSTRING(v);
}

/* Lecture d'un champ entier de l'instance (0 si absent ou d'un autre type). */
static int tel_int(ObjInstance* inst, const char* champ) {
    Value v;
    ObjString* k = obj_copy_string(champ, (int)strlen(champ));
    vm_push(OBJ_VAL(k));
    bool ok = table_get(&inst->fields, k, &v);
    vm_pop();
    if (!ok || !IS_INTEGER(v)) return 0;
    return (int)AS_INTEGER(v);
}

static ObjInstance* resolve_telemetrie_parametres(Value v, const char* fn) {
    if (!IS_INSTANCE(v)) {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, fn,
                              "native", fn, "arg", "1",
                              "expected", "TélémétrieParamètres",
                              "actual", "un autre type", NULL);
        return NULL;
    }
    ObjInstance* inst = AS_INSTANCE(v);
    if (inst->structName == NULL ||
        strcmp(inst->structName->chars, TEL_TYPE_CANON) != 0) {
        owl_emit_native_error(E_NATIVE_ARG_TYPE_MISMATCH, fn,
                              "native", fn, "arg", "1",
                              "expected", "TélémétrieParamètres",
                              "actual", inst->structName ? inst->structName->chars : "<anonyme>",
                              NULL);
        return NULL;
    }
    return inst;
}

/* Copie bornee d'une chaine vers un buffer fixe de la config. */
static void tel_copie(char* dst, size_t cap, const char* src) {
    snprintf(dst, cap, "%s", src ? src : "");
}

/* Hook d'anomalie branche sur le chokepoint runtime_error() de la VM : chaque
 * erreur runtime pousse une metrique de comptage (traitement « anomalie »). Le
 * message n'est pas conserve (faible cardinalite : un compteur, pas un log). */
static void tel_hook_anomalie(const char* message) {
    (void)message;
    owl_telemetrie_push_event("anomalie", 0, owl_telemetrie_vm_now_unix_ns());
}

/* ================================================================
 * Natives.
 * ================================================================ */

static Value fn_telemetrie_configure(int argCount, Value* args) {
    (void)argCount;
    ObjInstance* inst = resolve_telemetrie_parametres(args[0], "TélémétrieConfigure");
    if (inst == NULL) return NIL_VAL;

    /* Repart des defauts puis applique les champs poses : chaque Configure
     * remplace entierement la configuration precedente. */
    owl_telemetrie_config_defaut(&g_tel_cfg);
    tel_copie(g_tel_cfg.endpoint,      sizeof(g_tel_cfg.endpoint),      tel_str(inst, "Serveur"));
    tel_copie(g_tel_cfg.service_nom,   sizeof(g_tel_cfg.service_nom),   tel_str(inst, "Service"));
    tel_copie(g_tel_cfg.environnement, sizeof(g_tel_cfg.environnement), tel_str(inst, "Environnement"));
    tel_copie(g_tel_cfg.proxy,         sizeof(g_tel_cfg.proxy),         tel_str(inst, "Proxy"));
    tel_copie(g_tel_cfg.no_proxy,      sizeof(g_tel_cfg.no_proxy),      tel_str(inst, "SansProxy"));
    tel_copie(g_tel_cfg.ca_path,       sizeof(g_tel_cfg.ca_path),       tel_str(inst, "CertificatCA"));
    g_tel_cfg.capture = tel_int(inst, "Capture");   /* gate les attributs materiel */
    /* Attributs ressource poses a l'init : version d'app (runtime OWL) et
     * identite opt-in deja memorisee. L'OS est ajoute cote moteur. */
    tel_copie(g_tel_cfg.service_version, sizeof(g_tel_cfg.service_version), OWL_VERSION);
    tel_copie(g_tel_cfg.user_id,         sizeof(g_tel_cfg.user_id),         g_tel_user_id);
    g_tel_cfg.actif = 0;   /* staged : TelemetrieActive demarre explicitement */

    /* Reconfiguration a chaud interdite par le moteur (thread en vol) : son
     * refus est silencieux cote langage, pas une erreur utilisateur. */
    owl_telemetrie_init(&g_tel_cfg);
    return NIL_VAL;
}

/* Mecanique commune d'armement (TelemetrieActive + activation declarative) :
 * reapplique version/identite, force l'etat actif, (re)init le moteur, pose les
 * hooks d'auto-capture VM puis demarre l'exporteur. Suppose g_tel_cfg deja
 * renseignee et g_tel_active == false (appel garde par l'idempotence du caller). */
static void tel_arme(void) {
    tel_copie(g_tel_cfg.service_version, sizeof(g_tel_cfg.service_version), OWL_VERSION);
    tel_copie(g_tel_cfg.user_id,         sizeof(g_tel_cfg.user_id),         g_tel_user_id);
    g_tel_cfg.actif = 1;

    owl_telemetrie_init(&g_tel_cfg);
    vm_set_telemetrie_hooks(owl_telemetrie_push_event, tel_hook_anomalie);
    owl_telemetrie_start();
    g_tel_active = true;
}

static Value fn_telemetrie_active(int argCount, Value* args) {
    (void)argCount; (void)args;
    if (g_tel_active) return NIL_VAL;   /* idempotent */
    tel_arme();
    return NIL_VAL;
}

static Value fn_telemetrie_desactive(int argCount, Value* args) {
    (void)argCount; (void)args;
    vm_set_telemetrie_hooks(NULL, NULL);   /* restaure le cout zero cote VM */
    if (g_tel_active) {
        owl_telemetrie_stop();
        g_tel_cfg.actif = 0;
        g_tel_active = false;
    }
    return NIL_VAL;
}

static Value fn_telemetrie_est_active(int argCount, Value* args) {
    (void)argCount; (void)args;
    return BOOL_VAL(g_tel_active);
}

static Value fn_telemetrie_identifie_utilisateur(int argCount, Value* args) {
    (void)argCount;
    const char* nom = IS_STRING(args[0]) ? AS_CSTRING(args[0]) : "";
    tel_copie(g_tel_user_id, sizeof(g_tel_user_id), nom);
    tel_copie(g_tel_cfg.user_id, sizeof(g_tel_cfg.user_id), nom);
    owl_telemetrie_identifie(nom);   /* no-op si le moteur n'est pas initialise */
    return NIL_VAL;
}

static Value fn_telemetrie_envoie(int argCount, Value* args) {
    (void)argCount; (void)args;
    owl_telemetrie_flush();
    return NIL_VAL;
}

/* ================================================================
 * Signatures.
 * ================================================================ */
static const OwlParam p_none[]      = {{0}};
static const OwlParam p_configure[] = {
    {"param\xc3\xa8tres", "T\xc3\xa9l\xc3\xa9m\xc3\xa9trieParam\xc3\xa8tres",
     "parametres de telemetrie a appliquer"}, {0}
};
static const OwlParam p_identifie[] = {
    {"nom", "cha\xc3\xaene", "identifiant de l'utilisateur a associer aux evenements"}, {0}
};

static const OwlSignature sig_configure[]  = {{1, p_configure, "rien", NULL}, {0}};
static const OwlSignature sig_active[]      = {{0, p_none, "rien", NULL}, {0}};
static const OwlSignature sig_desactive[]   = {{0, p_none, "rien", NULL}, {0}};
static const OwlSignature sig_est_active[]  = {{0, p_none, "bool\xc3\xa9" "en",
    "Vrai si la telemetrie est active, Faux sinon"}, {0}};
static const OwlSignature sig_identifie[]   = {{1, p_identifie, "rien", NULL}, {0}};
static const OwlSignature sig_envoie[]      = {{0, p_none, "rien", NULL}, {0}};

#define T_DEF(fr, fr_ascii, en, df, de, sig, fn) \
    { .canonical = (fr), .canonicalAscii = (fr_ascii), .nameEN = (en), \
      .category = "T\xc3\xa9l\xc3\xa9m\xc3\xa9trie", .descFR = (df), .descEN = (de), \
      .signatures = (sig), .impl = (fn), .methodBindings = NULL }

static const OwlNativeDef DEFS_TELEMETRIE[] = {
    T_DEF("T\xc3\xa9l\xc3\xa9m\xc3\xa9trieConfigure", "TelemetrieConfigure", "TelemetryConfigure",
        "Applique une configuration (collecteur, service, environnement, portee, proxy, certificat) a la telemetrie applicative.",
        "Applies a configuration (collector, service, environment, scope, proxy, certificate) to the application telemetry.",
        sig_configure, fn_telemetrie_configure),
    T_DEF("T\xc3\xa9l\xc3\xa9m\xc3\xa9trieActive", "TelemetrieActive", "TelemetryEnable",
        "Active la telemetrie applicative : arme la capture automatique et demarre l'envoi des evenements au collecteur.",
        "Enables application telemetry: arms automatic capture and starts sending events to the collector.",
        sig_active, fn_telemetrie_active),
    T_DEF("T\xc3\xa9l\xc3\xa9m\xc3\xa9trieD\xc3\xa9sactive", "TelemetrieDesactive", "TelemetryDisable",
        "Desactive la telemetrie applicative : coupe la capture et arrete l'envoi des evenements.",
        "Disables application telemetry: stops capture and stops sending events.",
        sig_desactive, fn_telemetrie_desactive),
    T_DEF("T\xc3\xa9l\xc3\xa9m\xc3\xa9trieEstActive", "TelemetrieEstActive", "TelemetryIsEnabled",
        "Indique si la telemetrie applicative est actuellement active.",
        "Reports whether application telemetry is currently enabled.",
        sig_est_active, fn_telemetrie_est_active),
    T_DEF("T\xc3\xa9l\xc3\xa9m\xc3\xa9trieIdentifieUtilisateur", "TelemetrieIdentifieUtilisateur", "TelemetryIdentifyUser",
        "Associe un identifiant utilisateur (opt-in) aux evenements envoyes par la telemetrie, levant l'anonymat par defaut.",
        "Associates an opt-in user identifier with the events sent by telemetry, lifting the default anonymity.",
        sig_identifie, fn_telemetrie_identifie_utilisateur),
    T_DEF("T\xc3\xa9l\xc3\xa9m\xc3\xa9trieEnvoie", "TelemetrieEnvoie", "TelemetryFlush",
        "Force l'envoi immediat des evenements de telemetrie en attente, sans attendre le cycle d'envoi automatique.",
        "Forces the immediate sending of pending telemetry events, without waiting for the automatic send cycle.",
        sig_envoie, fn_telemetrie_envoie),
};

#undef T_DEF

/* ================================================================
 * Activation declarative.
 *
 * Appelee par project_run au lancement d'un projet dont le bloc
 * `est un Projet` a declare `Télémétrie = { ... Activée = Vrai }`, AVANT le
 * top-level (dependance avant orchestrateur). `cfg` est la config mappee depuis
 * la capture compile-time du champ. Pose la config comme source de verite puis
 * reutilise la mecanique d'armement de TelemetrieActive. Idempotent si deja
 * active (une bascule manuelle ulterieure Desactive/Active reste coherente : le
 * drapeau module g_tel_active reste l'unique source de verite de EstActive). */
void stdlib_telemetrie_boot(const OwlTelemetrieConfig* cfg) {
    if (g_tel_active) return;       /* deja arme : rien a faire */
    g_tel_cfg = *cfg;
    tel_arme();
}

/* ================================================================
 * Init.
 * ================================================================ */
void stdlib_telemetrie_init(void) {
    owl_telemetrie_config_defaut(&g_tel_cfg);

    owl_registry_register_module(DEFS_TELEMETRIE,
        (int)(sizeof(DEFS_TELEMETRIE) / sizeof(DEFS_TELEMETRIE[0])));
    owl_registry_register_types(TELEMETRIE_TYPES,
        (int)(sizeof(TELEMETRIE_TYPES) / sizeof(TELEMETRIE_TYPES[0])));
    owl_registry_register_enums(TELEMETRIE_ENUMS,
        (int)(sizeof(TELEMETRIE_ENUMS) / sizeof(TELEMETRIE_ENUMS[0])));
    owl_registry_register_consts(TELEMETRIE_CONSTS,
        (int)(sizeof(TELEMETRIE_CONSTS) / sizeof(TELEMETRIE_CONSTS[0])));

    ObjInstance* tpl = build_telemetrieParametres_template();
    vm_push(OBJ_VAL(tpl));
    vm_type_register(TEL_TYPE_CANON, OBJ_VAL(tpl));
    vm_pop();
}
