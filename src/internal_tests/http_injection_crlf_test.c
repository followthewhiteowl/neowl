// SPDX-License-Identifier: AGPL-3.0-only
/* http_injection_crlf_test.c —  (findings F8 + F14 + F17).
 *
 * Durcissement du client HTTP sortant contre l'injection CRLF (request
 * splitting / header smuggling). Trois points d'ecriture d'octets non fiables
 * dans la requete etaient recopies verbatim, sans neutraliser CR/LF/NUL :
 *
 *   F8  — en-tetes issus de httpRequete..Entete (envoie_build_headers) : une
 *         valeur `a\r\nX-Injected: 1` forgeait une fin de ligne et un 2e champ.
 *   F14 — path d'URL (parse_url) : un path `/a\r\nHost: evil` ecrit dans la
 *         request-line forgeait une fin de ligne.
 *   F17 — metadonnees d'une partie multipart (build_multipart_body) : name /
 *         filename / content_type ecrits sans neutraliser CR/LF ni le
 *         double-quote qui ferme la valeur d'un Content-Disposition.
 *
 * Choix : REJET, pas de strip silencieux. Un octet interdit fait echouer la
 * construction — la requete n'est pas emise amputee a l'insu de l'appelant.
 *
 * Les trois fonctions sont static dans stdlib_http.c ; elles sont exercees via
 * des hooks de test (owl_http_test_*) qui marshalent une entree simple vers la
 * vraie fonction et rendent soit le buffer produit, soit le refus.
 *
 * Execute via `owl --self-test-net` (cf. main.c), sous vm_init : les entrees
 * Entete / multipart sont des objets OWL (assoc array, JSON). */

#include <stdio.h>
#include <string.h>

#include "../vm.h"

/* Hooks exposes par stdlib_http.c (hors chemin de production). */
extern int owl_http_test_entete_build(const char* cle, int cl,
                                      const char* val, int vl,
                                      char* out, int out_cap);
extern int owl_http_test_multipart_build(const char* name, const char* filename,
                                        const char* ctype,
                                        char* out, int out_cap);
extern int owl_http_test_url_parse(const char* url, int urllen,
                                   char* out_path, int out_cap);

static int g_pass = 0;
static int g_fail = 0;

static void chk(int ok, const char* label, int ligne) {
    if (ok) g_pass++;
    else { g_fail++; fprintf(stderr, "  FAIL [%s] (ligne %d)\n", label, ligne); }
}

int http_injection_crlf_self_test_run(void) {
    printf("== Injection CRLF client HTTP (fix/2809 F8/F14/F17) ==\n");
    char buf[2048];
    int r;

    /* ---- F8 : en-tetes Entete ---- */
    /* Legitime : un seul champ, octet pour octet inchange. */
    r = owl_http_test_entete_build("X-Foo", 5, "bar", 3, buf, sizeof buf);
    chk(r == 12 && strcmp(buf, "X-Foo: bar\r\n") == 0,
        "F8 en-tete legitime construit inchange", __LINE__);
    /* CR/LF dans la valeur : interdit — ne forge PAS de 2e en-tete. */
    r = owl_http_test_entete_build("X-Foo", 5, "bar\r\nX-Injected: 1", 18,
                                   buf, sizeof buf);
    chk(r == -1, "F8 valeur CRLF rejetee (pas de 2e en-tete)", __LINE__);
    /* NUL dans la valeur. */
    r = owl_http_test_entete_build("X-Foo", 5, "a\0b", 3, buf, sizeof buf);
    chk(r == -1, "F8 valeur NUL rejetee", __LINE__);
    /* CR/LF dans la cle. */
    r = owl_http_test_entete_build("X\r\nEvil", 7, "v", 1, buf, sizeof buf);
    chk(r == -1, "F8 cle CRLF rejetee", __LINE__);
    /* Nom d'en-tete non conforme au token RFC 7230 (espace interne). */
    r = owl_http_test_entete_build("Bad Name", 8, "v", 1, buf, sizeof buf);
    chk(r == -1, "F8 nom d'en-tete non-token rejete", __LINE__);

    /* ---- F14 : path d'URL ---- */
    /* Legitime : path + query recopies tels quels. */
    r = owl_http_test_url_parse("http://h/ok/path?q=1", 20, buf, sizeof buf);
    chk(r == 0 && strcmp(buf, "/ok/path?q=1") == 0, "F14 path legitime", __LINE__);
    /* CR/LF dans le path : interdit — ne forge PAS de fin de request-line. */
    r = owl_http_test_url_parse("http://h/a\r\nHost: evil", 22, buf, sizeof buf);
    chk(r == -1, "F14 path CRLF rejete", __LINE__);
    /* NUL dans le path. */
    r = owl_http_test_url_parse("http://h/a\0b", 12, buf, sizeof buf);
    chk(r == -1, "F14 path NUL rejete", __LINE__);

    /* ---- F17 : metadonnees multipart ---- */
    /* Legitime : name + filename entre guillemets, content_type tel quel. */
    r = owl_http_test_multipart_build("field", "file.txt", "text/plain",
                                      buf, sizeof buf);
    chk(r > 0 && strstr(buf, "name=\"field\"") != NULL
             && strstr(buf, "filename=\"file.txt\"") != NULL,
        "F17 multipart legitime", __LINE__);
    /* Double-quote dans le name : ferme la valeur du Content-Disposition. */
    r = owl_http_test_multipart_build("a\"b", "f.txt", "text/plain",
                                      buf, sizeof buf);
    chk(r == -1, "F17 name contenant un guillemet rejete", __LINE__);
    /* CR/LF dans le filename. */
    r = owl_http_test_multipart_build("name", "f\r\n.txt", "text/plain",
                                      buf, sizeof buf);
    chk(r == -1, "F17 filename CRLF rejete", __LINE__);
    /* CR/LF dans le content_type. */
    r = owl_http_test_multipart_build("name", "f.txt", "text/plain\r\nX: 1",
                                      buf, sizeof buf);
    chk(r == -1, "F17 content_type CRLF rejete", __LINE__);

    printf("Injection CRLF: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
