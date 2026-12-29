// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef owl_stdlib_amqp_h
#define owl_stdlib_amqp_h

/* Client AMQP 0-9-1 / RabbitMQ — 2e client protocolaire sur le
 * socle Message Queue E1 (, ), apres MQTT.
 *
 * Lot A (courant) : type reifie amqpConnection (parametres de connexion) +
 * natives AMQPConnecte / AMQPDéconnecte. La connexion ouvre UN channel auto
 * en interne (channels CACHES cote utilisateur, decision surface hors-canon
 * validee dev 2026-09-15). Ce Lot A est livre en STUB : la surface + le type
 * sont enregistres au registry, mais le handshake wire n'est pas encore code
 * (AMQPConnecte renvoie Faux). La lane conformance RabbitMQ est donc ROUGE
 * tant que le Lot A n'est pas passe au vert (gate dev sur l'encodage wire).
 *
 * Lots ulterieurs : DeclareQueue/DeclareEchange/Lie, Publie (basic.publish),
 * Consomme (basic.consume) + livraison E1, Attend (pompe), Acquitte (ack).
 *
 * Le wire AMQP 0-9-1 (frames method/header/body, field-tables, SASL PLAIN)
 * n'est PAS dans la doc : reference = spec OASIS AMQP 0-9-1. La surface
 * OWL (noms, signatures) est HORS-CANON (aucun equivalent canon) : concue puis
 * validee dev, record ADR de cloture. */

#include "value.h"
#include <stddef.h>

void stdlib_amqp_init(void);

/* ---------- Seam de test C-interne : bornes anti-DoS de l'attente ----------
 * Compteurs de la DERNIERE attente synchrone bornee (amqp_expect /
 * amqp_await_confirm) : trames async re-injectees et octets cumules
 * re-injectes avant match ou abort. Remis a zero au debut de chaque attente.
 * Permettent au self-test de prouver qu'un serveur hostile qui streame des
 * trames async (heartbeats/content-frames) sans jamais repondre est BORNE :
 * la boucle ne consomme ni toutes les trames ni toute la memoire. */
size_t owl_amqp_derniere_attente_trames_async(void);
size_t owl_amqp_derniere_attente_octets_reinjectes(void);

/* ---------- Seam de test C-interne : plafond du corps d'une livraison ----------
 * Bornes anti-OOM de l'assemblage Basic.Deliver multi-trame (CWE-770). Un broker
 * hostile peut annoncer un body_size multi-Go dans le content-header, ou streamer
 * des body-frames au-dela du plafond : OOM pendant AMQPAttend. Compteur de
 * livraisons rejetees pour dépassement + capacite maximale du tampon de corps
 * observee. Remis a zero par owl_amqp_livraison_seams_raz. Permettent au self-test
 * de prouver qu'un corps surdimensionne est rejete SANS accumulation. */
size_t owl_amqp_livraison_rejets(void);
size_t owl_amqp_livraison_body_cap_pic(void);
void   owl_amqp_livraison_seams_raz(void);

/* Ferme la connexion vivante d'une amqpConnection sans emettre de
 * Connection.Close (teardown C : referme la socket, libere le transport).
 * No-op si la session n'est pas une connexion ouverte. Seam de test. */
void owl_amqp_ferme(Value session);

#endif /* owl_stdlib_amqp_h */
