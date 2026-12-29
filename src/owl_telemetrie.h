// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef owl_telemetrie_h
#define owl_telemetrie_h

/* ================================================================
 * MOTEUR D'EXPORT DE TELEMETRIE — OTLP/HTTP+JSON
 *
 * Sous-systeme d'observabilite isole de la VM. Un thread exporteur
 * dedie draine une file plate bornee alimentee par le thread VM, agrege
 * les evenements en metriques OTLP (Sum + Histogram), serialise en JSON
 * et POST vers un collecteur OTLP via net_tcp_tls (proxy + TLS + CA
 * custom).
 *
 * ================= REGLE D'OR (isolation GC) =================
 *
 * La VM OWL est un singleton mono-thread ; son GC et son allocateur
 * (owl_realloc) ne sont PAS verrouilles. L'exporteur tourne dans SON
 * thread : il ne touche donc JAMAIS un Obj* / Value / ObjString / table OWL,
 * et n'alloue JAMAIS via owl_realloc. Tout ce qui franchit la frontiere
 * VM -> exporteur est un enregistrement C PLAT : un nom strdup'e, une
 * duree (uint64) et un timestamp (uint64), copies sous mutex puis
 * liberes apres serialisation. Memes contraintes que owl_parallel
 * (workers sur double* bruts) et l'executeur HTTP (octets copies, §2).
 *
 * Toute allocation cote exporteur passe par malloc/realloc/free libc,
 * JAMAIS owl_realloc : l'allocateur VM declenche gc_collect() sans
 * verrou et marcherait vm.stack depuis un thread tiers.
 * ================================================================ */

#include <stddef.h>
#include <stdint.h>

#include "common.h"

/* ---------------------------------------------------------------
 * Portee de capture (drapeaux combinables).
 *
 * Source de verite unique partagee par la surface langage (enum Capture +
 * constantes, stdlib_telemetrie.c) et le moteur (emission conditionnelle des
 * attributs ressource). MATERIEL commande l'emission des attributs materiel
 * non-identifiants (host.arch, os.description, nombre de coeurs, RAM totale).
 * --------------------------------------------------------------- */
#define OWL_CAPTURE_TEMPS      0x01
#define OWL_CAPTURE_ANOMALIES  0x02
#define OWL_CAPTURE_MATERIEL   0x04

/* ---------------------------------------------------------------
 * Configuration — struct C PLATE.
 *
 * Le type OWL TelemetrieParametres (ticket 3) se mappera dessus ; aucune
 * dependance OWL ici. Les chaines sont copiees telles quelles a l'init.
 * --------------------------------------------------------------- */
typedef struct OwlTelemetrieConfig {
    int    actif;                 /* 0 -> aucun thread, cout nul (zero off) */

    int    capture;               /* OR de OWL_CAPTURE_* ; gate l'emission des
                                   * attributs ressource optionnels (materiel). */

    char   endpoint[512];         /* base OTLP, ex. "https://otel.hote:4318".
                                   * "/v1/metrics" est ajoute automatiquement. */
    char   service_nom[128];      /* resource attribute service.name */
    char   service_version[64];   /* resource attribute service.version */
    char   environnement[64];     /* resource attribute deployment.environment ("" -> omis) */
    char   user_id[128];          /* resource attribute enduser.id ("" -> omis, dé-anon opt-in) */

    char   proxy[512];            /* override explicite ; "" -> variables d'env */
    char   no_proxy[512];         /* exclusions explicites ; "" -> variables d'env */
    char   ca_path[512];          /* PEM CA custom ; "" -> bundle Mozilla embarque */
    int    verify_level;          /* OwlTlsVerifyLevel (NONE/CHAIN/FULL) */

    int    timeout_connexion_ms;  /* connexion TCP (0 -> defaut) */
    int    timeout_reponse_ms;    /* lecture de la reponse (0 -> defaut) */

    size_t file_capacite;         /* borne de la file plate (0 -> defaut) */
    int    flush_intervalle_ms;   /* flush periodique du thread (0 -> defaut) */
} OwlTelemetrieConfig;

/* Remplit cfg avec les defauts (actif=0). A appeler avant de surcharger. */
void owl_telemetrie_config_defaut(OwlTelemetrieConfig* cfg);

/* ---------------------------------------------------------------
 * Cycle de vie — tout sur le THREAD PRINCIPAL sauf push_event.
 * --------------------------------------------------------------- */

/* Copie la config et PRE-INITIALISE la pile TLS (owl_tls_global_init +
 * owl_tcp_global_init) sur le thread principal : sans ca, le premier
 * handshake du thread exporteur courserait sur l'init paresseuse non
 * verrouillee de g_cacert/g_drbg. Idempotent (re-init remplace la
 * config tant qu'aucun thread ne tourne). Retourne false si la pile TLS
 * refuse de s'initialiser. N'alloue et ne demarre aucun thread. */
bool owl_telemetrie_init(const OwlTelemetrieConfig* cfg);

/* Demarre le thread exporteur SI la telemetrie est active. Si inactive,
 * ne cree AUCUN thread et retourne true (succes = rien a faire). */
bool owl_telemetrie_start(void);

/* ---------------------------------------------------------------
 * Horloges du THREAD VM.
 *
 * Helpers plats, pur OS/libc, appeles depuis le thread VM par l'auto-capture
 * (vm.c) pour dater les procedures. Ils vivent ici pour eviter d'inclure
 * windows.h dans vm.c (ou il collisionnerait avec scanner.h::TokenType, cf.
 * owl_os.c). Aucun acces au tas OWL : simple lecture d'horloge.
 * --------------------------------------------------------------- */

/* Horloge MONOTONE en microsecondes (mesure de duree ; QueryPerformanceCounter
 * sous Windows, CLOCK_MONOTONIC ailleurs). */
uint64_t owl_telemetrie_vm_now_us(void);

/* Horloge MUR en nanosecondes depuis l'epoque unix (timestamp d'evenement). */
uint64_t owl_telemetrie_vm_now_unix_ns(void);

/* Pousse un evenement plat dans la file bornee. Appele depuis le thread
 * VM : les donnees sont COPIEES (nom strdup'e) sous le verrou de file,
 * puis la fonction rend la main IMMEDIATEMENT. Ne bloque JAMAIS la VM.
 * File saturee -> l'evenement est DROPPE (politique drop-new, cf. .c) et
 * un compteur de pertes est incremente (exporte comme metrique). No-op
 * si la telemetrie est inactive. */
void owl_telemetrie_push_event(const char* traitement_nom,
                               uint64_t duree_us,
                               uint64_t timestamp_unix_ns);

/* Associe un identifiant utilisateur (dé-anon opt-in) aux événements : il
 * devient l'attribut ressource enduser.id du prochain lot. Met à jour la
 * config vivante sous verrou. No-op si le moteur n'est pas initialisé (la
 * couche d'activation stocke l'identité et la réapplique à l'init). Passer
 * "" retire l'identifiant. */
void owl_telemetrie_identifie(const char* user_id);

/* Drain SYNCHRONE : garantit que tout evenement deja en file a l'appel
 * est serialise et emis avant de rendre la main. Appelable depuis le
 * thread principal. No-op si inactive. */
void owl_telemetrie_flush(void);

/* Arrete le thread exporteur : signale l'arret, le thread draine une
 * derniere fois puis se termine, et stop() JOINT proprement. No-op si
 * aucun thread ne tourne. */
void owl_telemetrie_stop(void);

/* stop() + libere toutes les ressources du moteur (file, config). A
 * appeler une fois au teardown. */
void owl_telemetrie_shutdown(void);

/* ---------------------------------------------------------------
 * Introspection — RESERVE AUX TESTS.
 * --------------------------------------------------------------- */

/* Nombre d'evenements droppes pour cause de file pleine depuis l'init. */
uint64_t owl_telemetrie_dropped_count(void);

/* Nombre de lots (batches) effectivement emis vers le collecteur. */
uint64_t owl_telemetrie_batches_envoyes(void);

/* 1 ssi le thread exporteur tourne. Sert a prouver le contrat « zero
 * thread quand la telemetrie est desactivee ». */
int owl_telemetrie_thread_actif(void);

#endif /* owl_telemetrie_h */
