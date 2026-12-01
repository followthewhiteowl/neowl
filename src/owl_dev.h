// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef OWL_DEV_H
#define OWL_DEV_H

/* `owl dev <fichier|dossier>` — boucle de live-coding pour le rendu serveur
 *. Reprend le montage d'`owl serve` (listener + pool + executeur
 * owning-VM) et y ajoute une couche de developpement :
 *
 *   - un WRAPPER sur le handler de reponse : il sert lui-meme un flux SSE sur
 *     GET /__owl_dev/reload (tenu par le wrapper, hors executeur VM), et injecte
 *     un petit client de reload avant </body> dans les reponses text/html ;
 *   - un WATCH par polling mtime du dossier projet (.owl + statiques) ;
 *   - un RELOAD : a la sauvegarde, recompile ; si vert -> nouvel executeur
 *     swappe derriere le listener persistant + `event: reload` pousse sur les
 *     connexions SSE ; si rouge -> l'ancien executeur reste debout, l'erreur
 *     s'affiche au terminal.
 *
 * `owl serve` (production) n'est PAS touche : aucune injection, aucun endpoint
 * sous /__owl_dev, aucun watch. Cette couche est strictement dev-only.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OwlDevServeur OwlDevServeur;

/* Frontiere a servir : tableaux paralleles empruntes le temps de l'appel a
 * owl_dev_demarre (l'executeur et le watch en prennent une copie profonde).
 * `racine` = dossier du projet a surveiller (mtime polling, recursif en mode
 * projet). */
typedef struct {
    const char* const* noms;       /* stems (name) par fichier */
    const char* const* chemins;    /* chemins complets (relus au reload) */
    const char* const* sources;    /* contenus initiaux */
    int                nb;
    int                entree;      /* index du fichier d'entree */
    int                mode_projet; /* isProjectMode (bool) */
    const char*        racine;      /* dossier a surveiller */
    const char*        bind_adr;    /* NULL -> "127.0.0.1" */
    int                port;        /* 0 -> port ephemere */
} OwlDevOptions;

/* Compile+valide la frontiere (au moins un ServiceREST), bind le listener,
 * demarre l'executeur + le pool + le thread de watch, et imprime le message de
 * demarrage sur `out` (NULL = silencieux). NULL sur erreur avec err_out rempli.
 * Le service tourne jusqu'a owl_tcp_server_arret_demande() (Ctrl-C). */
OwlDevServeur* owl_dev_demarre(const OwlDevOptions* opts, FILE* out,
                               char* err_out, size_t err_out_cap);

/* Bloque jusqu'a la demande d'arret (Ctrl-C). */
void owl_dev_attend(OwlDevServeur* d);

void owl_dev_libere(OwlDevServeur* d);

#ifdef __cplusplus
}
#endif

#endif /* OWL_DEV_H */
