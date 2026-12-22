// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef OWL_RESOURCE_RUNTIME_H
#define OWL_RESOURCE_RUNTIME_H

/*  — ressources projet EMBARQUEES (deploiement mono-exe).
 *
 * Miroir du registre des assets statiques HTTP embarques
 * (owl_service_static_embedded_*, src/http_service_runtime.c) mais pour les
 * ressources de PROJET declarees dans le champ Ressources/Resources du bloc
 * `est un Projet`. Un exe produit par owl-build embarque le contenu de chaque
 * ressource sous forme de blob deflate raw (-15) linke dans le binaire : le main
 * genere les enregistre ici au demarrage (owl_resource_embedded_add), et les
 * natives fChargeRessource / fExtraitRessource les relisent depuis la memoire
 * AVANT toute lecture disque (le chemin disque declare etant absent sur la
 * machine de deploiement).
 *
 * Cle d'acces = NOM DE FICHIER (basename), aligne sur la cle canon des natives
 * *Ressource (divergence avec les assets HTTP, cles par prefixe d'URL + relpath).
 *
 * Cycle de vie INDEPENDANT du compile : peuple UNE fois au demarrage de l'exe
 * packagE. En `owl run` / `owl test` le registre reste vide -> fallback disque
 * naturel (resolution relative a la frontiere projet). */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char*                nom;       /* nom de fichier (basename), cle d'acces */
    const unsigned char* deflated;  /* octets deflate brut (-15) ; pointeur vers data statique de l'exe (NON possede) */
    unsigned             compLen;   /* longueur compressee (deflate) */
    unsigned             origLen;   /* longueur originale (apres inflate) */
} OwlEmbeddedResource;

/* Enregistre une ressource embarquee (nom copie ; deflated reference tel quel,
 * suppose vivre aussi longtemps que le process). Ignore si nom NULL/vide ou
 * deflated NULL. */
void owl_resource_embedded_add(const char* nom, const unsigned char* deflated,
                               unsigned compLen, unsigned origLen);

/* Apparie un nom de fichier exact (casse sensible, coherent avec la cle canon
 * des natives *Ressource). Retourne l'entree (blob + tailles) ou NULL. */
const OwlEmbeddedResource* owl_resource_embedded_find(const char* nom);

/* Vide le registre (symetrie avec les autres reset). Libere les noms copies ;
 * les blobs references ne sont pas possedes. */
void owl_resource_embedded_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* OWL_RESOURCE_RUNTIME_H */
