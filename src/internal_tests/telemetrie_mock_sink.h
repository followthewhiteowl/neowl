// SPDX-License-Identifier: AGPL-3.0-only
/* telemetrie_mock_sink.h — faux collecteur OTLP local en clair (loopback).
 *
 * Accepte UNE connexion, lit la requete HTTP (ligne + entetes + corps selon
 * Content-Length) et repond 200. Pur C/socket, aucune dependance OWL : le
 * collecteur ne touche jamais la VM (regle d'or GC, cf. owl_telemetrie.h).
 *
 * Factorise depuis telemetrie_export_test.c pour etre partage par
 * le test E2E de la chaine complete. La variante TLS/proxy/stall du
 * self-test export n'est pas reprise ici : le E2E emprunte le chemin direct en
 * clair, seul necessaire pour prouver que les metriques auto-captees arrivent. */

#ifndef owl_telemetrie_mock_sink_h
#define owl_telemetrie_mock_sink_h

#include <stddef.h>

#define TELE_MOCK_CAP (64 * 1024)

typedef struct {
    int    port;                          /* port ecoute reel, rempli au demarrage */
    int    port_demande_;                 /* port fixe souhaite (0 -> ephemere) */
    int    timeout_s_;                    /* fenetre d'acceptation (0 -> 5 s) */
    char   requete[TELE_MOCK_CAP + 1];    /* ligne de requete + entetes */
    char   corps[TELE_MOCK_CAP + 1];      /* corps HTTP capture */
    size_t corps_len;
    void*  thread_;                       /* handle de thread interne (opaque) */
    int    demarre_;
} TeleMockSink;

/* Lie un socket loopback sur un port libre puis attend UNE connexion dans un
 * thread detache. Retourne 1 et renseigne ->port si l'ecoute est prete, 0
 * sinon. A appeler avant de configurer l'endpoint du moteur de telemetrie. */
int  tele_mock_sink_demarre(TeleMockSink* m);

/* Variante : lie un port FIXE (port > 0 ; 0 -> ephemere comme ci-dessus) et
 * laisse jusqu'a timeout_s secondes (0 -> 5 s) pour recevoir la connexion. Sert
 * aux demos ou l'endpoint doit etre connu d'avance (projet.owl declaratif) et ou
 * le client est un vrai processus owl lance apres l'ecoute. ->port reflete le
 * port effectivement lie. */
int  tele_mock_sink_demarre_ex(TeleMockSink* m, int port, int timeout_s);

/* Joint le thread du sink. A appeler APRES le flush synchrone cote client :
 * le sink a alors deja servi la requete et capture son corps. */
void tele_mock_sink_joint(TeleMockSink* m);

#endif /* owl_telemetrie_mock_sink_h */
