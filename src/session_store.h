// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef OWL_SESSION_STORE_H
#define OWL_SESSION_STORE_H

/* session_store — store de session par visiteur, mode MEMOIRE ( Lot B).
 *
 * Carte `id -> instance de session` vivante pour la vie du serveur (VM unique,
 * ). L'instance est une ObjInstance (clone d'une Structure liee par
 * SessionStructure), gardee vivante via une racine GC persistante (gc.h) : la
 * carte survit a chaque cycle de requete comme les globales de service
 * (serve_etat_persistant, ), sans balayage de pile C.
 *
 * Mode MEMOIRE uniquement ici. sessionFichier / sessionCookie = Lot C. */

#include "value.h"
#include <stddef.h>
#include <stdbool.h>

/* Genere un id de session opaque haute-entropie (hex, ~128 bits). Ecrit dans
 * `out` (NUL-termine) ; `cap` doit valoir >= 33. Retourne 0 si ok, -1 sinon. */
int owl_session_generate_id(char* out, size_t cap);

/* Recupere l'instance de session associee a `id` (store memoire). Retourne true
 * et ecrit *out si `id` est connu, false sinon. */
bool owl_session_store_get(const char* id, Value* out);

/* Enregistre (ou remplace) l'instance de session sous `id`. L'instance est
 * gardee vivante (racine GC persistante) pour la vie du serveur. */
void owl_session_store_save(const char* id, Value instance);

/* Extrait la valeur du cookie nomme `name` depuis un en-tete Cookie brut
 * (ex "a=1; owlsession=deadbeef; b=2"). Retourne true et ecrit `out`
 * (NUL-termine, tronque a `cap`) si trouve, false sinon. */
bool owl_session_cookie_extract(const char* cookieHeader, const char* name,
                                char* out, size_t cap);

/* ---  Lot C : lecture d'environnement (cle HMAC via CleEnv) --- */

/* true si la variable d'environnement `name` existe (meme vide). */
bool owl_session_env_present(const char* name);
/* Copie la valeur de la variable d'env `name` dans `out` (NUL-termine, tronque
 * a `cap`). Retourne true si trouvee. */
bool owl_session_env_copy(const char* name, char* out, size_t cap);

/* ---  Lot C : backend FICHIER (stateful disque) --- */

/* Serialise l'instance de session en JSON et l'ecrit sous
 * ./.owl_sessions/<id>.json (relatif au CWD = dossier du service). Cree le
 * dossier au besoin. Retourne 0 si ok, -1 sinon. */
int owl_session_file_save(const char* id, Value instance);
/* Charge ./.owl_sessions/<id>.json et le deserialise en instance typee
 * `structName`. Retourne true et ecrit *out si le fichier existe et parse. */
bool owl_session_file_load(const char* id, const char* structName, Value* out);

/* ---  Lot C : backend COOKIE (stateless, signe HMAC) --- */

/* Encode l'instance pour un transport cookie : b64url(JSON) + "." + HMAC-hex,
 * signe avec `key`. Retourne un buffer malloc'd (a liberer via free), *outLen
 * rempli. Si la valeur encodee depasse `maxLen`, retourne NULL et met
 * *oversize=true (le reste du temps *oversize=false). NULL sinon. */
char* owl_session_cookie_encode(Value instance, const char* key, size_t keyLen,
                                size_t maxLen, size_t* outLen, bool* oversize);
/* Verifie la signature HMAC de `cookieVal` puis deserialise en instance typee
 * `structName`. Retourne true et ecrit *out UNIQUEMENT si la signature est
 * valide et le JSON parse ; false si trafique ou malforme (l'appelant repart
 * alors sur une session fraiche, jamais sur la donnee trafiquee). */
bool owl_session_cookie_decode(const char* cookieVal, const char* key,
                               size_t keyLen, const char* structName,
                               Value* out);

#endif /* OWL_SESSION_STORE_H */
