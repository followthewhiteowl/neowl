// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#include "resource_runtime.h"

#include <stdlib.h>
#include <string.h>

/* Registre durable des ressources projet embarquees. Chemin
 * PARALLELE aux assets statiques HTTP : meme principe de store
 * append-only peuple une fois au demarrage de l'exe produit, mais clE par nom
 * de fichier (cle canon des natives *Ressource) au lieu d'un prefixe d'URL. */

static OwlEmbeddedResource* g_resources = NULL;
static int g_resource_count = 0;
static int g_resource_capacity = 0;

static char* res_dup_cstr(const char* s) {
    size_t n = strlen(s) + 1;
    char* d = (char*)malloc(n);
    if (d != NULL) memcpy(d, s, n);
    return d;
}

void owl_resource_embedded_reset(void) {
    for (int i = 0; i < g_resource_count; i++) {
        free(g_resources[i].nom);
    }
    free(g_resources);
    g_resources = NULL;
    g_resource_count = 0;
    g_resource_capacity = 0;
}

void owl_resource_embedded_add(const char* nom, const unsigned char* deflated,
                               unsigned compLen, unsigned origLen) {
    if (nom == NULL || nom[0] == '\0') return;
    if (deflated == NULL) return;
    if (g_resource_count >= g_resource_capacity) {
        int cap = g_resource_capacity == 0 ? 8 : g_resource_capacity * 2;
        g_resources = (OwlEmbeddedResource*)realloc(
            g_resources, (size_t)cap * sizeof(OwlEmbeddedResource));
        g_resource_capacity = cap;
    }
    g_resources[g_resource_count].nom      = res_dup_cstr(nom);
    g_resources[g_resource_count].deflated = deflated;
    g_resources[g_resource_count].compLen  = compLen;
    g_resources[g_resource_count].origLen  = origLen;
    g_resource_count++;
}

const OwlEmbeddedResource* owl_resource_embedded_find(const char* nom) {
    if (nom == NULL) return NULL;
    for (int i = 0; i < g_resource_count; i++) {
        if (g_resources[i].nom != NULL && strcmp(g_resources[i].nom, nom) == 0)
            return &g_resources[i];
    }
    return NULL;
}
