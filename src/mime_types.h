// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef OWL_MIME_TYPES_H
#define OWL_MIME_TYPES_H

/* Table d'extension -> type MIME curee (jeu fini de formats courants) et
 * reniflage d'image par octets de signature. Pur C, sans surface OWL :
 * sert les natives fContentType / fEstUneImage (stdlib_file.c).
 *
 * La table est volontairement bornee aux formats courants (images,
 * documents bureautiques, archives, texte/web, audio, video, polices).
 * Elle est figee et extensible : ajouter une ligne dans MIME_TABLE
 * (src/mime_types.c), par ordre alphabetique d'extension.
 */

#include <stddef.h>

/* Type MIME d'un chemin, deduit de l'extension du dernier segment.
 * Resolution insensible a la casse. Renvoie une chaine statique.
 * Extension inconnue, absente, ou point situe dans un segment de dossier
 * -> "application/octet-stream". Jamais NULL. */
const char* owl_mime_type_from_path(const char* path);

/* Vrai (1) si les premiers octets correspondent a une signature d'image
 * reconnue (PNG, JPEG, GIF, BMP, WebP, TIFF, icone), 0 sinon.
 * `data` peut etre NULL si `len == 0`. */
int owl_mime_sniff_is_image(const unsigned char* data, size_t len);

#endif /* OWL_MIME_TYPES_H */
