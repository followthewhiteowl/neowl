/*  — `owl openapi <service.owl>` : requestBody pour un corps
 * `Formulaire` (application/x-www-form-urlencoded, ).
 *
 * Même patron que tests/cli/openapi/openapi_cli_scan.c : on invoque le vrai
 * binaire owl.exe sur une fixture de service REST et on scanne le JSON
 * produit, sans dépendance de parseur JSON (cf. json_key_has_value /
 * window_contains_pair, tolérants pretty/compact et ordre de clés).
 *
 * ROUGE ATTENDU AUJOURD'HUI : src/http_openapi.c ne connaît que deux formes
 * de requestBody (multipart/form-data ou application/json structuré) ; un
 * corps Formulaire (ni multipart, ni paramètre structuré) ne tombe dans
 * aucune des deux branches -> aucun requestBody n'est émis pour l'opération
 * `Inscription` de la fixture.
 *
 * Couvre :
 *   1. requestBody présent pour l'opération Formulaire.
 *   2. content-type application/x-www-form-urlencoded.
 *   3. schema objet, properties listant chaque champ du Formulaire par nom.
 *   4. non-régression : l'opération multipart voisine garde son
 *      multipart/form-data, pas basculée en urlencoded.
 *
 * Exit code : 0 si toutes les assertions passent, 1 sinon.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
#define POPEN _popen
#define PCLOSE _pclose
#else
#define POPEN popen
#define PCLOSE pclose
#endif

static char* run_capture(const char* cmdline) {
    FILE* fp = POPEN(cmdline, "r");
    if (!fp) return NULL;
    size_t cap = 65536, len = 0;
    char* buf = (char*)malloc(cap);
    buf[0] = '\0';
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (len + n + 1 > cap) {
            cap = (cap + n + 1) * 2;
            buf = (char*)realloc(buf, cap);
        }
        memcpy(buf + len, chunk, n);
        len += n;
        buf[len] = '\0';
    }
    PCLOSE(fp);
    return buf;
}

static char* run_owl_openapi(const char* owlBin, const char* fixture) {
    char cmd[1024];
    snprintf(cmd, sizeof cmd, "\"%s\" openapi %s 2>&1", owlBin, fixture);
    char full[1200];
    snprintf(full, sizeof full, "\"%s\"", cmd);
    return run_capture(full);
}

static const char* json_find_key(const char* text, const char* from, const char* key) {
    char pat[256];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    return strstr(from ? from : text, pat);
}

static int json_key_has_value(const char* text, const char* key, const char* value) {
    const char* p = text;
    size_t keylen = strlen(key);
    while ((p = json_find_key(text, p, key)) != NULL) {
        const char* q = p + keylen + 2;
        while (isspace((unsigned char)*q)) q++;
        if (*q != ':') { p += 1; continue; }
        q++;
        while (isspace((unsigned char)*q)) q++;
        if (strncmp(q, value, strlen(value)) == 0) return 1;
        p += 1;
    }
    return 0;
}

static int count_occurrences(const char* text, const char* needle) {
    int n = 0;
    const char* p = text;
    size_t nl = strlen(needle);
    while ((p = strstr(p, needle)) != NULL) { n++; p += nl; }
    return n;
}

static int window_contains_pair(const char* text,
                                 const char* anchor_key, const char* anchor_value,
                                 const char* pair_key, const char* pair_value,
                                 int window) {
    const char* p = text;
    size_t akeylen = strlen(anchor_key);
    size_t textlen = strlen(text);
    while ((p = json_find_key(text, p, anchor_key)) != NULL) {
        const char* q = p + akeylen + 2;
        while (isspace((unsigned char)*q)) q++;
        if (*q == ':') {
            const char* v = q + 1;
            while (isspace((unsigned char)*v)) v++;
            if (strncmp(v, anchor_value, strlen(anchor_value)) == 0) {
                const char* start = (p - text > window) ? p - window : text;
                const char* endp  = (p + window < text + textlen) ? p + window : text + textlen;
                size_t blen = (size_t)(endp - start);
                char* buf = (char*)malloc(blen + 1);
                memcpy(buf, start, blen);
                buf[blen] = '\0';
                int hit = json_key_has_value(buf, pair_key, pair_value);
                free(buf);
                if (hit) return 1;
            }
        }
        p += 1;
    }
    return 0;
}

static int g_fail = 0;
static void check(int ok, const char* label) {
    if (!ok) { g_fail++; fprintf(stderr, "  FAIL [%s]\n", label); }
}

int main(int argc, char** argv) {
    const char* owlBin = (argc > 1) ? argv[1] : "../../build/owl.exe";
    const char* fixture = "tests/internal_fixtures/cli_openapi/service_formulaire.owl";

    char* out = run_owl_openapi(owlBin, fixture);

    if (!out || !*out) {
        fprintf(stderr, "ERREUR: sortie vide pour %s (commande non executee)\n", fixture);
        free(out);
        return 1;
    }

    /* --- requestBody present pour l'operation Formulaire --- */
    check(strstr(out, "\"/api/inscription\"") != NULL,
          "c1_chemin_inscription_present");
    check(window_contains_pair(out, "/api/inscription", "{", "requestBody", "{", 400),
          "c1_requestbody_present_sur_inscription");

    /* --- content-type application/x-www-form-urlencoded --- */
    check(strstr(out, "application/x-www-form-urlencoded") != NULL,
          "c2_content_type_urlencoded_present");
    check(window_contains_pair(out, "/api/inscription", "{",
                                "application/x-www-form-urlencoded", "{", 400),
          "c2_content_type_urlencoded_dans_operation_inscription");

    /* --- schema objet, properties = chaque champ du Formulaire par nom --- */
    check(window_contains_pair(out, "application/x-www-form-urlencoded", "{",
                                "type", "\"object\"", 300),
          "c3_schema_type_object");
    check(window_contains_pair(out, "application/x-www-form-urlencoded", "{",
                                "properties", "{", 300),
          "c3_schema_properties_present");
    check(strstr(out, "\"nom\"") != NULL, "c3_champ_formulaire_nom_present");
    check(strstr(out, "\"email\"") != NULL, "c3_champ_formulaire_email_present");
    check(strstr(out, "\"\xc3\xa2ge\"") != NULL, "c3_champ_formulaire_age_present");

    /* --- non-regression : l'operation multipart voisine garde son content-type --- */
    check(strstr(out, "\"/api/avatar\"") != NULL,
          "c4_chemin_avatar_present");
    check(window_contains_pair(out, "/api/avatar", "{", "multipart/form-data", "{", 400),
          "c4_avatar_garde_multipart_form_data");
    check(!window_contains_pair(out, "/api/avatar", "{",
                                 "application/x-www-form-urlencoded", "{", 400),
          "c4_avatar_pas_bascule_en_urlencoded");
    check(count_occurrences(out, "multipart/form-data") == 1,
          "c4_multipart_form_data_unique_occurrence");
    check(count_occurrences(out, "application/x-www-form-urlencoded") == 1,
          "c4_urlencoded_unique_occurrence");

    free(out);

    if (g_fail == 0) {
        printf("openapi_formulaire_scan: RESULT: GREEN (0 echec)\n");
        return 0;
    }
    printf("openapi_formulaire_scan: RESULT: RED (%d echec(s))\n", g_fail);
    return 1;
}
