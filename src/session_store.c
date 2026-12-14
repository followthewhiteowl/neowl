// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* session_store.c — store de session par visiteur, mode MEMOIRE ( Lot B).
 *
 * La carte `id -> instance` est un ObjAssocArray (cle chaine, valeur variant)
 * tenu dans un slot statique enregistre comme racine GC persistante.
 * Le GC marque la carte a chaque cycle -> toutes les instances stockees
 * survivent entre les requetes sans balayage de pile C. vm_free remet le slot
 * a NIL (owl_persistent_roots_reset_all) ; la carte est recreee paresseusement
 * au prochain acces. */

#include "session_store.h"

#include "object.h"
#include "vm.h"
#include "gc.h"
#include "owl_os.h"   /* owl_getenv / owl_fopen — frontiere UTF-8 */

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#ifdef _WIN32
#define SESS_MKDIR(p) owl_mkdir_one(p)
#else
#include <sys/stat.h>
#define SESS_MKDIR(p) mkdir((p), 0755)
#endif

/* owl_random_bytes vit dans stdlib_crypto.c (owl_stdlib.h) ; declare ici pour
 * ne pas aspirer tout owl_stdlib.h (registry/scanner) dans cette TU minimale. */
extern int owl_random_bytes(unsigned char* buf, size_t len);
/* HMAC-SHA256 hex brut (stdlib_crypto.c) : signature des cookies de session. */
extern int owl_hmac_sha256_hex(const unsigned char* msg, size_t msgLen,
                               const unsigned char* key, size_t keyLen,
                               char out[65]);
/* (De)serialisation JSON guidee (stdlib_json.c). */
extern char* owl_json_serialize_value_compact(Value v, size_t* outLen);
extern int   owl_json_bind_body(const char* typeName, const char* body,
                                size_t len, Value* out);

#define OWL_SESSION_DIR ".owl_sessions"

/* Carte id -> instance, racine GC persistante. NIL tant qu'aucune session. */
static Value g_session_map = NIL_VAL;
static bool  g_root_registered = false;

static ObjAssocArray* session_map_ensure(void) {
    if (!g_root_registered) {
        owl_register_persistent_value_root(&g_session_map);
        g_root_registered = true;
    }
    if (!IS_ASSOC_ARRAY(g_session_map)) {
        ObjAssocArray* m = obj_new_assoc(ASSOC_KEY_STRING, ASSOC_OPT_NONE,
                                         ASSOC_VALUE_VARIANT);
        g_session_map = OBJ_VAL(m);
    }
    return AS_ASSOC_ARRAY(g_session_map);
}

int owl_session_generate_id(char* out, size_t cap) {
    if (!out || cap < 33) return -1;
    unsigned char rnd[16];
    if (owl_random_bytes(rnd, sizeof(rnd)) != 0) return -1;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(rnd); i++) {
        out[i * 2]     = hex[(rnd[i] >> 4) & 0xF];
        out[i * 2 + 1] = hex[rnd[i] & 0xF];
    }
    out[sizeof(rnd) * 2] = '\0';
    return 0;
}

bool owl_session_store_get(const char* id, Value* out) {
    if (!id || !id[0]) return false;
    ObjAssocArray* m = session_map_ensure();
    ObjString* k = obj_copy_string(id, (int)strlen(id));
    vm_push(OBJ_VAL(k));
    int exists = 0;
    Value v = obj_assoc_get(m, k, &exists);
    vm_pop();   /* k */
    if (!exists) return false;
    if (out) *out = v;
    return true;
}

void owl_session_store_save(const char* id, Value instance) {
    if (!id || !id[0]) return;
    ObjAssocArray* m = session_map_ensure();
    bool instIsObj = IS_OBJ(instance);
    if (instIsObj) vm_push(instance);     /* root : obj_copy_string alloue la cle */
    ObjString* k = obj_copy_string(id, (int)strlen(id));
    vm_push(OBJ_VAL(k));
    obj_assoc_set(m, k, instance);        /* pousse a/key/value en interne */
    vm_pop();                             /* k */
    if (instIsObj) vm_pop();              /* instance */
}

bool owl_session_cookie_extract(const char* cookieHeader, const char* name,
                                char* out, size_t cap) {
    if (!cookieHeader || !name || !name[0] || !out || cap == 0) return false;
    size_t nlen = strlen(name);
    const char* p = cookieHeader;
    while (*p) {
        /* Saute les separateurs ("; ") et espaces de tete de paire. */
        while (*p == ' ' || *p == ';' || *p == '\t') p++;
        if (!*p) break;
        const char* key = p;
        while (*p && *p != '=' && *p != ';') p++;
        size_t klen = (size_t)(p - key);
        if (*p == '=' && klen == nlen && memcmp(key, name, nlen) == 0) {
            p++;   /* saute '=' */
            const char* val = p;
            while (*p && *p != ';') p++;
            size_t vlen = (size_t)(p - val);
            if (vlen >= cap) vlen = cap - 1;
            memcpy(out, val, vlen);
            out[vlen] = '\0';
            return true;
        }
        /* Avance jusqu'a la fin de cette paire. */
        while (*p && *p != ';') p++;
    }
    return false;
}

/* ===================================================================
 *  Lot C — environnement (cle HMAC via CleEnv)
 * =================================================================== */

bool owl_session_env_present(const char* name) {
    if (!name || !name[0]) return false;
    return owl_getenv(name) != NULL;
}

bool owl_session_env_copy(const char* name, char* out, size_t cap) {
    if (!name || !name[0] || !out || cap == 0) return false;
    const char* v = owl_getenv(name);
    if (v == NULL) return false;
    size_t n = strlen(v);
    if (n >= cap) n = cap - 1;
    memcpy(out, v, n);
    out[n] = '\0';
    return true;
}

/* ===================================================================
 *  Lot C — backend FICHIER (stateful disque, JSON par id)
 * =================================================================== */

/* Compose ./.owl_sessions/<id>.json dans `out`. true si tient dans `cap` et que
 * l'id ne contient que des caracteres surs (hex : pas de traversee de chemin). */
static bool session_file_path(const char* id, char* out, size_t cap) {
    if (!id || !id[0]) return false;
    for (const char* p = id; *p; p++) {
        char c = *p;
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')
                  || (c >= 'A' && c <= 'F');
        if (!ok) return false;   /* id non-hex : rejet (anti path-traversal) */
    }
    int n = snprintf(out, cap, "%s/%s.json", OWL_SESSION_DIR, id);
    return n > 0 && (size_t)n < cap;
}

int owl_session_file_save(const char* id, Value instance) {
    char path[512];
    if (!session_file_path(id, path, sizeof(path))) return -1;

    size_t jlen = 0;
    bool instIsObj = IS_OBJ(instance);
    if (instIsObj) vm_push(instance);   /* root pendant la serialisation */
    char* json = owl_json_serialize_value_compact(instance, &jlen);
    if (instIsObj) vm_pop();
    if (json == NULL) return -1;

    SESS_MKDIR(OWL_SESSION_DIR);   /* no-op si deja present */
    FILE* f = owl_fopen(path, "wb");
    if (f == NULL) { free(json); return -1; }
    size_t wr = fwrite(json, 1, jlen, f);
    int err = (wr != jlen) || ferror(f);
    fclose(f);
    free(json);
    return err ? -1 : 0;
}

bool owl_session_file_load(const char* id, const char* structName, Value* out) {
    char path[512];
    if (!session_file_path(id, path, sizeof(path))) return false;
    FILE* f = owl_fopen(path, "rb");
    if (f == NULL) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return false; }
    char* buf = (char*)malloc((size_t)sz > 0 ? (size_t)sz : 1);
    if (buf == NULL) { fclose(f); return false; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    int rerr = ferror(f);
    fclose(f);
    if (rerr) { free(buf); return false; }
    Value v = NIL_VAL;
    int rc = owl_json_bind_body(structName, buf, rd, &v);
    free(buf);
    if (rc != 0 || !IS_INSTANCE(v)) return false;
    if (out) *out = v;
    return true;
}

/* ===================================================================
 *  Lot C — backend COOKIE (stateless, signe HMAC)
 * =================================================================== */

/* base64url SANS padding (alphabet URL-safe : - et _ au lieu de + et /). Le
 * cookie-value RFC 6265 interdit entre autres ';', ',', espace et '"' : cet
 * alphabet n'en contient aucun, et notre separateur signature est '.'. */
static const char B64URL[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

static char* b64url_encode(const unsigned char* in, size_t len, size_t* outLen) {
    size_t olen = (len + 2) / 3 * 4;   /* borne haute avec padding */
    char* out = (char*)malloc(olen + 1);
    if (out == NULL) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = (unsigned)in[i] << 16;
        int rem = (int)(len - i);
        if (rem > 1) v |= (unsigned)in[i + 1] << 8;
        if (rem > 2) v |= (unsigned)in[i + 2];
        out[o++] = B64URL[(v >> 18) & 0x3F];
        out[o++] = B64URL[(v >> 12) & 0x3F];
        if (rem > 1) out[o++] = B64URL[(v >> 6) & 0x3F];
        if (rem > 2) out[o++] = B64URL[v & 0x3F];
    }
    out[o] = '\0';
    if (outLen) *outLen = o;
    return out;
}

static int b64url_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

static char* b64url_decode(const char* in, size_t len, size_t* outLen) {
    char* out = (char*)malloc(len / 4 * 3 + 3);
    if (out == NULL) return NULL;
    size_t o = 0;
    unsigned v = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        int d = b64url_val(in[i]);
        if (d < 0) { free(out); return NULL; }   /* caractere illegal */
        v = (v << 6) | (unsigned)d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (char)((v >> bits) & 0xFF);
        }
    }
    out[o] = '\0';
    if (outLen) *outLen = o;
    return out;
}

/* Comparaison a temps constant (anti timing-oracle sur la signature). */
static int ct_memcmp(const char* a, const char* b, size_t n) {
    unsigned char diff = 0;
    for (size_t i = 0; i < n; i++) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff;   /* 0 = egal */
}

char* owl_session_cookie_encode(Value instance, const char* key, size_t keyLen,
                                size_t maxLen, size_t* outLen, bool* oversize) {
    if (oversize) *oversize = false;
    size_t jlen = 0;
    bool instIsObj = IS_OBJ(instance);
    if (instIsObj) vm_push(instance);
    char* json = owl_json_serialize_value_compact(instance, &jlen);
    if (instIsObj) vm_pop();
    if (json == NULL) return NULL;

    size_t plen = 0;
    char* payload = b64url_encode((const unsigned char*)json, jlen, &plen);
    free(json);
    if (payload == NULL) return NULL;

    char sig[65];
    if (owl_hmac_sha256_hex((const unsigned char*)payload, plen,
                            (const unsigned char*)key, keyLen, sig) != 0) {
        free(payload);
        return NULL;
    }
    size_t siglen = strlen(sig);
    size_t total = plen + 1 + siglen;   /* payload + '.' + signature */
    if (total > maxLen) {
        free(payload);
        if (oversize) *oversize = true;
        return NULL;
    }
    char* cookie = (char*)malloc(total + 1);
    if (cookie == NULL) { free(payload); return NULL; }
    memcpy(cookie, payload, plen);
    cookie[plen] = '.';
    memcpy(cookie + plen + 1, sig, siglen);
    cookie[total] = '\0';
    free(payload);
    if (outLen) *outLen = total;
    return cookie;
}

bool owl_session_cookie_decode(const char* cookieVal, const char* key,
                               size_t keyLen, const char* structName,
                               Value* out) {
    if (!cookieVal || !cookieVal[0]) return false;
    /* Separe au DERNIER '.' : payload b64url a gauche, signature hex a droite. */
    const char* dot = strrchr(cookieVal, '.');
    if (dot == NULL || dot == cookieVal || dot[1] == '\0') return false;
    size_t plen = (size_t)(dot - cookieVal);
    const char* sigGot = dot + 1;
    if (strlen(sigGot) != 64) return false;   /* HMAC-SHA256 = 64 hex */

    char sigExp[65];
    if (owl_hmac_sha256_hex((const unsigned char*)cookieVal, plen,
                            (const unsigned char*)key, keyLen, sigExp) != 0) {
        return false;
    }
    if (ct_memcmp(sigGot, sigExp, 64) != 0) return false;   /* trafique */

    size_t jlen = 0;
    char* json = b64url_decode(cookieVal, plen, &jlen);
    if (json == NULL) return false;
    Value v = NIL_VAL;
    int rc = owl_json_bind_body(structName, json, jlen, &v);
    free(json);
    if (rc != 0 || !IS_INSTANCE(v)) return false;
    if (out) *out = v;
    return true;
}
