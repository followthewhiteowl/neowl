// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* stdlib_html.c — Atelier HTML in-language : type HtmlNœud + rendu.
 *
 * Un seul type compose first-class, construit par litteral `{ }` :
 *
 *   n est un HtmlNœud = {Balise = p, Attributs = {"class":"x"}, Enfants = [...]}
 *
 *   - Balise   : une valeur de l'enum baliseHTML (nom de balise standard) OU
 *                une chaine libre (web-component `<my-widget>`). Dans le
 *                litteral, un identifiant nu (`p`, `li`, `a`) vaut sa graphie :
 *                l'enum baliseHTML est AUTO-VALUEE (le nom EST la valeur),
 *                contrairement aux enums a constantes (rôleUtilisateur -> "user").
 *   - Attributs : map ordonnee chaine->chaine (tableau associatif), construite
 *                par un sous-litteral a cles-chaine `{"cle":"valeur"}` (separateur
 *                ':'). Ordre d'insertion preserve au rendu.
 *   - Enfants  : un HtmlNœud (element), une chaine (texte ECHAPPE) ou un tableau
 *                de ces deux-la (aplati). Modele recursif uniforme.
 *
 * La construction `{ }` et le cas particulier `Balise`/`Attributs` sont cables
 * cote compilateur (instance-literal). Ici vivent : l'enum, le type + son
 * template vm.types, la factory d'attributs (__HtmlAttrsNew) et la restitution
 * HtmlNœudVersChaîne (echappement par defaut, balises vides sans fermeture).
 *
 * Le vocabulaire HTML (noms de balises) est un standard W3C externe, EN-only,
 * exempte de l'invariant 3 (bilinguisme) — cf. . Le TYPE et les
 * fonctions, eux, restent bilingues.
 */

#include "owl_stdlib.h"
#include "owl_registry.h"
#include "owl_errors.h"
#include "owl_sb.h"
#include "vm.h"
#include "html_tag_vocab.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ================================================================
 * Enum baliseHTML — vocabulaire W3C externe (EN-only, invariant 3 exempte).
 *
 * Les valeurs (OWL_HTML_TAG_VOCAB, source unique dans html_tag_vocab.h) sont
 * les noms de balises eux-memes (auto-valuees), PAS des references a des
 * constantes nommees : d'ou values_are_literal=true, qui exempte l'enum de la
 * regle self-test 5 (enum_value_orphan).
 * ================================================================ */

static const OwlEnum E_baliseHTML = {
    .name = "baliseHTML", .nameAscii = "baliseHTML", .nameEN = "htmlTag",
    .category = "HTML",
    .descFR = "Noms de balises HTML5 standard, valeurs suggerees pour la "
              "propriete Balise d'un HtmlNœud. Une chaine libre reste acceptee "
              "(composant web, ex \"my-widget\").",
    .descEN = "Standard HTML5 tag names, suggested values for the Tag property "
              "of an HtmlNode. A free-form string is also accepted (web "
              "component, e.g. \"my-widget\").",
    .values = OWL_HTML_TAG_VOCAB,
    .combinable = false,
    .values_are_literal = true,
};

static const OwlEnum* const HTML_ENUMS[] = { &E_baliseHTML };

/* Balises vides (void elements) : rendues sans fermeture ni enfant. */
static bool html_tag_is_void(const char* tag) {
    static const char* const VOID_TAGS[] = {
        "area", "base", "br", "col", "embed", "hr", "img", "input",
        "link", "meta", "source", "track", "wbr", NULL
    };
    if (tag == NULL) return false;
    for (const char* const* v = VOID_TAGS; *v; v++)
        if (strcasecmp(tag, *v) == 0) return true;
    return false;
}

/* ================================================================
 * Factory des attributs (__HtmlAttrsNew) — emise par le compilateur sur le
 * sous-litteral `Attributs = {...}`. Tableau associatif chaine->chaine,
 * casse-SENSIBLE (les attributs HTML gardent leur graphie), ordre d'insertion
 * preserve (storage keys[]/values[] paralleles).
 * ================================================================ */

static Value fn_html_attrs_new(int argCount, Value* args) {
    (void)argCount; (void)args;
    return OBJ_VAL(obj_new_assoc(ASSOC_KEY_STRING, 0, ASSOC_VALUE_CHAINE));
}

/* ================================================================
 * Rendu HtmlNœudVersChaîne
 * ================================================================ */

static void html_escape_text(SB* out, const char* s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        switch (c) {
            case '&': sb_puts(out, "&amp;"); break;
            case '<': sb_puts(out, "&lt;");  break;
            case '>': sb_puts(out, "&gt;");  break;
            default:  sb_putn(out, &c, 1);   break;
        }
    }
}

static void html_escape_attr(SB* out, const char* s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        switch (c) {
            case '&':  sb_puts(out, "&amp;");  break;
            case '"':  sb_puts(out, "&quot;"); break;
            case '<':  sb_puts(out, "&lt;");   break;
            case '>':  sb_puts(out, "&gt;");   break;
            default:   sb_putn(out, &c, 1);    break;
        }
    }
}

/* Lecture d'un champ de l'instance (exact + repli accent/casse). L'instance est
 * rootee par l'appelant (args[0] sur la pile) : le lookup transitoire est sur. */
static bool html_node_field(const ObjInstance* inst, const char* name, Value* out) {
    ObjString* k = obj_copy_string(name, (int)strlen(name));
    if (table_get((Table*)&inst->fields, k, out)) return true;
    ObjString* fk = table_find_key_case_insensitive((Table*)&inst->fields, name);
    if (fk != NULL) return table_get((Table*)&inst->fields, fk, out);
    return false;
}

/* Contenu textuel brut (JS/CSS) : <script>/<style> ne portent pas du HTML, leur
 * texte est restitue tel quel (l'echappement casserait `a < b`). */
static bool html_tag_is_raw_text(const char* tag) {
    return strcasecmp(tag, "script") == 0 || strcasecmp(tag, "style") == 0;
}

/* raw=true : les enfants chaine sont rendus verbatim (contexte <script>/<style>),
 * sinon echappes (texte HTML). */
static void html_render_value(SB* out, Value v, bool raw);

static void html_render_node(SB* out, ObjInstance* node) {
    Value baliseV, attrsV, enfantsV;
    const char* tag = "";
    if (html_node_field(node, "Balise", &baliseV) && IS_STRING(baliseV))
        tag = AS_CSTRING(baliseV);

    sb_puts(out, "<");
    sb_puts(out, tag);

    if (html_node_field(node, "Attributs", &attrsV) && IS_ASSOC_ARRAY(attrsV)) {
        ObjAssocArray* a = AS_ASSOC_ARRAY(attrsV);
        for (int i = 0; i < a->count; i++) {
            ObjString* key = a->keys[i];
            Value      val = a->values[i];
            if (key == NULL) continue;
            /* Attribut booleen : Vrai -> forme nue (sans ="...") ; Faux -> omis. */
            if (IS_BOOL(val)) {
                if (AS_BOOL(val)) {
                    sb_puts(out, " ");
                    sb_putn(out, key->chars, (size_t)key->length);
                }
                continue;
            }
            sb_puts(out, " ");
            sb_putn(out, key->chars, (size_t)key->length);
            sb_puts(out, "=\"");
            if (IS_STRING(val)) {
                html_escape_attr(out, AS_CSTRING(val),
                                 (size_t)AS_STRING(val)->length);
            } else if (IS_MULTILINGUE(val)) {
                /* Valeur d'attribut multilingue : meme aplatissement langue
                 * active que pour un enfant texte. */
                ObjString* s = value_to_string(val);
                html_escape_attr(out, s->chars, (size_t)s->length);
            }
            sb_puts(out, "\"");
        }
    }

    /* Balise vide : aucune fermeture, aucun enfant rendu. */
    if (html_tag_is_void(tag)) {
        sb_puts(out, ">");
        return;
    }

    bool raw = html_tag_is_raw_text(tag);
    sb_puts(out, ">");
    if (html_node_field(node, "Enfants", &enfantsV))
        html_render_value(out, enfantsV, raw);
    sb_puts(out, "</");
    sb_puts(out, tag);
    sb_puts(out, ">");
}

/* Un enfant a deux natures (HtmlNœud / chaine) ; un tableau est une liste
 * aplatie de ces deux-la. */
static void html_render_value(SB* out, Value v, bool raw) {
    if (IS_STRING(v)) {
        if (raw)
            sb_putn(out, AS_CSTRING(v), (size_t)AS_STRING(v)->length);
        else
            html_escape_text(out, AS_CSTRING(v), (size_t)AS_STRING(v)->length);
        return;
    }
    if (IS_ARRAY(v)) {
        ObjArray* arr = AS_ARRAY(v);
        for (int i = 0; i < arr->elements.count; i++)
            html_render_value(out, arr->elements.values[i], raw);
        return;
    }
    if (IS_INSTANCE(v)) {
        html_render_node(out, AS_INSTANCE(v));
        return;
    }
    if (IS_MULTILINGUE(v)) {
        /* Une chaineMultilingue posee directement en enfant s'aplatit vers la
         * langue active, comme tout texte (value_to_string gere la resolution
         * + fallback langue). Sans ca : rendu vide silencieux. */
        ObjString* s = value_to_string(v);
        if (raw)
            sb_putn(out, s->chars, (size_t)s->length);
        else
            html_escape_text(out, s->chars, (size_t)s->length);
        return;
    }
    /* Null / autre : rien (un Enfants non pose ne rend pas de texte). */
}

/* Restitution d'un arbre complet : DOCTYPE HTML5 auto quand la RACINE est
 * <html> (jamais sur un fragment ni sur un nœud imbrique), puis le nœud. */
static void html_render_root(ObjInstance* root, SB* out) {
    Value rootBalise;
    if (html_node_field(root, "Balise", &rootBalise) && IS_STRING(rootBalise)
        && strcasecmp(AS_CSTRING(rootBalise), "html") == 0)
        sb_puts(out, "<!DOCTYPE html>");
    html_render_node(out, root);
}

static Value fn_html_noeud_vers_chaine(int argCount, Value* args) {
    (void)argCount;
    if (!IS_INSTANCE(args[0]))
        return OBJ_VAL(obj_copy_string("", 0));

    ObjInstance* root = AS_INSTANCE(args[0]);
    SB sb; sb_init(&sb);
    html_render_root(root, &sb);
    Value r = OBJ_VAL(obj_copy_string(sb.p ? sb.p : "", (int)sb.len));
    sb_free(&sb);
    return r;
}

/* ================================================================
 * Parseur ChaîneVersHtmlNœud — tokenizer + tree-builder MAISON, STRICT.
 *
 * Mono-racine : un seul element racine, entierement ferme, est accepte. Tout
 * HTML mal-forme (balise non fermee, mismatch de fermeture, '<' invalide,
 * attribut non termine, racine multiple ou absente) pose ErreurDétectée = Vrai
 * (via owl_emit_native_error, qui arme aussi la sentinelle g_err_fresh) et
 * renvoie un HtmlNœud vide. Aller-retour exact avec HtmlNœudVersChaîne : le
 * texte et les valeurs d'attribut sont des-echappes a l'entree, re-echappes a
 * la sortie.
 * ================================================================ */

#define OWL_HTML_PARSE_MAX_DEPTH 512

static bool html_is_name_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static bool html_is_name_char(char c) {
    return html_is_name_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

/* Void tag sur une tranche (non NUL-terminee). Les noms de balises sont courts ;
 * au-dela du tampon, ce n'est de toute facon pas une void tag standard. */
static bool html_tag_is_void_slice(const char* s, int n) {
    char buf[64];
    if (n <= 0 || n >= (int)sizeof(buf)) return false;
    memcpy(buf, s, (size_t)n);
    buf[n] = '\0';
    return html_tag_is_void(buf);
}

/* Des-echappe une tranche HTML (&lt; &gt; &amp; &quot;) dans `out`. Reciproque
 * exacte de html_escape_text/html_escape_attr pour l'aller-retour. */
static void html_unescape_into(SB* out, const char* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        if (s[i] == '&') {
            size_t rem = n - i;
            if (rem >= 4 && memcmp(s + i, "&lt;", 4) == 0)  { sb_puts(out, "<");  i += 4; continue; }
            if (rem >= 4 && memcmp(s + i, "&gt;", 4) == 0)  { sb_puts(out, ">");  i += 4; continue; }
            if (rem >= 5 && memcmp(s + i, "&amp;", 5) == 0) { sb_puts(out, "&");  i += 5; continue; }
            if (rem >= 6 && memcmp(s + i, "&quot;", 6) == 0){ sb_puts(out, "\""); i += 6; continue; }
        }
        sb_putn(out, &s[i], 1);
        i++;
    }
}

/* Cree un HtmlNœud {Balise=<tag>, Attributs={}, Enfants=[]} comme le litteral.
 * Le nœud est auto-rooté pendant sa propre construction (chaque champ via un
 * helper GC-safe + vm_push du nœud), puis rendu a l'appelant qui doit l'enraciner
 * (racine : vm_push ; enfant : obj_array_push dans les Enfants du parent) AVANT
 * toute allocation suivante. outEnfants/outAttrs recoivent les conteneurs. */
static ObjInstance* html_make_node(const char* tag, int taglen,
                                   ObjArray** outEnfants, ObjAssocArray** outAttrs) {
    ObjString* name = obj_copy_string("HtmlN\xc5\x93ud", 9);  /* "HtmlNœud" = 9 octets */
    vm_push(OBJ_VAL(name));
    ObjInstance* node = obj_new_instance(name);
    vm_pop();

    vm_push(OBJ_VAL(node));  /* enracine le nœud pendant qu'on pose ses champs */
    ObjString* balise = obj_copy_string(tag, taglen);
    inst_field_set_value(node, "Balise", OBJ_VAL(balise));
    ObjAssocArray* attrs = obj_new_assoc(ASSOC_KEY_STRING, 0, ASSOC_VALUE_CHAINE);
    inst_field_set_value(node, "Attributs", OBJ_VAL(attrs));
    ObjArray* enfants = obj_new_array();
    inst_field_set_value(node, "Enfants", OBJ_VAL(enfants));
    vm_pop();

    if (outEnfants) *outEnfants = enfants;
    if (outAttrs)   *outAttrs   = attrs;
    return node;
}

/* Parse la liste d'attributs d'une balise ouvrante (p positionne juste apres le
 * nom de balise) jusqu'au '>' ou '/>'. `node` est deja enracine (via l'arbre),
 * donc `attrs` est atteignable : les allocations d'attributs sont sures. Avance
 * *pp au-dela du '>' ; pose *selfClose. Renvoie false sur mal-formation
 * (attribut non termine, guillemet manquant, '/' isole, fin prematuree). */
static bool html_parse_attrs(const char** pp, const char* end,
                             ObjAssocArray* attrs, bool* selfClose) {
    const char* p = *pp;
    *selfClose = false;
    for (;;) {
        while (p < end && isspace((unsigned char)*p)) p++;
        if (p >= end) { *pp = p; return false; }
        if (*p == '>') { p++; *pp = p; return true; }
        if (*p == '/') {
            if (p + 1 < end && p[1] == '>') { *selfClose = true; p += 2; *pp = p; return true; }
            *pp = p; return false;
        }
        const char* ns = p;
        while (p < end && *p != '=' && *p != '>' && *p != '/' && !isspace((unsigned char)*p)) p++;
        int nlen = (int)(p - ns);
        if (nlen == 0) { *pp = p; return false; }
        while (p < end && isspace((unsigned char)*p)) p++;
        if (p < end && *p == '=') {
            p++;
            while (p < end && isspace((unsigned char)*p)) p++;
            if (p >= end || (*p != '"' && *p != '\'')) { *pp = p; return false; }
            char q = *p; p++;
            const char* vs = p;
            while (p < end && *p != q) p++;
            if (p >= end) { *pp = p; return false; }  /* valeur non terminee */
            const char* ve = p;
            p++;  /* guillemet fermant */
            SB vb; sb_init(&vb);
            html_unescape_into(&vb, vs, (size_t)(ve - vs));
            Value sval = OBJ_VAL(obj_copy_string(vb.p ? vb.p : "", (int)vb.len));
            obj_assoc_put_cstr(attrs, ns, nlen, sval);
            sb_free(&vb);
        } else {
            /* Attribut booleen (sans valeur) : forme nue au rendu. */
            obj_assoc_put_cstr(attrs, ns, nlen, BOOL_VAL(true));
        }
    }
}

static Value fn_chaine_vers_html_noeud(int argCount, Value* args) {
    (void)argCount;
    const char* src = "";
    size_t srclen = 0;
    if (IS_STRING(args[0])) {
        src = AS_CSTRING(args[0]);
        srclen = (size_t)AS_STRING(args[0])->length;
    }

    const char* p   = src;
    const char* end = src + srclen;

    ObjInstance* openStack[OWL_HTML_PARSE_MAX_DEPTH];
    ObjArray*    openEnfants[OWL_HTML_PARSE_MAX_DEPTH];
    int depth = 0;

    ObjInstance* root = NULL;
    bool haveRoot = false;  /* une racine a ete ouverte */
    bool rooted   = false;  /* root vm_push'e (a depiler en sortie) */
    bool error    = false;

    while (p < end && !error) {
        if (*p == '<') {
            if (p + 1 < end && p[1] == '/') {
                /* Balise fermante </tag>. */
                p += 2;
                const char* ns = p;
                while (p < end && *p != '>' && !isspace((unsigned char)*p)) p++;
                int nlen = (int)(p - ns);
                while (p < end && *p != '>') p++;
                if (p >= end) { error = true; break; }
                p++;  /* '>' */
                if (depth == 0) { error = true; break; }  /* fermeture orpheline */
                ObjInstance* top = openStack[depth - 1];
                Value bv;
                const char* topTag = "";
                int topLen = 0;
                if (html_node_field(top, "Balise", &bv) && IS_STRING(bv)) {
                    topTag = AS_CSTRING(bv);
                    topLen = AS_STRING(bv)->length;
                }
                if (nlen != topLen || strncasecmp(ns, topTag, (size_t)nlen) != 0) {
                    error = true; break;  /* mismatch de fermeture */
                }
                depth--;
            } else {
                /* Balise ouvrante <tag ...>. */
                p++;
                if (p >= end || !html_is_name_start(*p)) { error = true; break; }
                const char* ns = p;
                while (p < end && html_is_name_char(*p)) p++;
                int nlen = (int)(p - ns);
                if (depth == 0 && haveRoot) { error = true; break; }  /* racine multiple */

                ObjArray* enf = NULL;
                ObjAssocArray* attrs = NULL;
                ObjInstance* node = html_make_node(ns, nlen, &enf, &attrs);
                if (depth == 0) {
                    root = node;
                    haveRoot = true;
                    vm_push(OBJ_VAL(root));  /* racine enracinee pour tout le parse */
                    rooted = true;
                } else {
                    obj_array_push(openEnfants[depth - 1], OBJ_VAL(node));
                }

                bool selfClose = false;
                if (!html_parse_attrs(&p, end, attrs, &selfClose)) { error = true; break; }

                bool isVoid = html_tag_is_void_slice(ns, nlen);
                if (!isVoid && !selfClose) {
                    if (depth >= OWL_HTML_PARSE_MAX_DEPTH) { error = true; break; }
                    openStack[depth]   = node;
                    openEnfants[depth]  = enf;
                    depth++;
                }
            }
        } else {
            /* Texte. */
            if (depth == 0) {
                if (!isspace((unsigned char)*p)) { error = true; break; }  /* texte hors racine */
                p++;
            } else {
                const char* ts = p;
                while (p < end && *p != '<') p++;
                SB tb; sb_init(&tb);
                html_unescape_into(&tb, ts, (size_t)(p - ts));
                Value txt = OBJ_VAL(obj_copy_string(tb.p ? tb.p : "", (int)tb.len));
                obj_array_push(openEnfants[depth - 1], txt);
                sb_free(&tb);
            }
        }
    }

    if (!error) {
        if (depth != 0)       error = true;  /* element(s) non ferme(s) */
        else if (!haveRoot)   error = true;  /* aucune racine */
    }

    Value result;
    if (error) {
        owl_emit_native_error(E_NATIVE_PARSE_ERROR, "ChaineVersHtmlNoeud",
                              "value", "HTML", "expected", "HTML bien forme", NULL);
        if (rooted) vm_pop();
        ObjArray* e2 = NULL;
        ObjAssocArray* a2 = NULL;
        result = OBJ_VAL(html_make_node("", 0, &e2, &a2));
    } else {
        result = OBJ_VAL(root);
        if (rooted) vm_pop();
    }
    return result;
}

/* ================================================================
 * Points d'entree C pour le rendu implicite cote service HTTP (,
 * Lot B). Un HtmlNœud pose en MoiMême..Réponse..Corps se rend tout seul : le
 * service lit la valeur, verifie que c'est un HtmlNœud, et sert l'arbre rendu.
 * ================================================================ */

/* True si `v` est une instance de type HtmlNœud (canon accentue, ASCII ou EN).
 * Le type est pose a la construction par litteral et clone depuis le template,
 * donc structName porte toujours la graphie canon "HtmlNœud" ; les variantes
 * sont acceptees par robustesse. */
bool owl_html_value_est_noeud(Value v) {
    if (!IS_INSTANCE(v)) return false;
    ObjInstance* inst = AS_INSTANCE(v);
    if (inst->structName == NULL) return false;
    const char* n = inst->structName->chars;
    return strcasecmp(n, "HtmlN\xc5\x93ud") == 0   /* HtmlNœud */
        || strcasecmp(n, "HtmlNoeud") == 0
        || strcasecmp(n, "HtmlNode") == 0;
}

/* Rend l'arbre `inst` en chaine HTML (meme logique que HtmlNœudVersChaîne).
 * Retourne un tampon malloc NUL-termine (APPELANT LIBERE via free) ; *outLen
 * recoit la longueur en octets (hors NUL final). NULL si allocation echoue. */
char* owl_html_render_to_cstr(ObjInstance* inst, size_t* outLen) {
    SB sb; sb_init(&sb);
    html_render_root(inst, &sb);
    size_t n = sb.len;
    char* buf = (char*)malloc(n + 1);
    if (buf != NULL) {
        if (n > 0 && sb.p != NULL) memcpy(buf, sb.p, n);
        buf[n] = '\0';
        if (outLen != NULL) *outLen = n;
    }
    sb_free(&sb);
    return buf;
}

/* True si `v` est un tableau NON vide dont CHAQUE element est un HtmlNœud : un
 * fragment HTML multi-racines, rendu par concatenation sans enveloppe. Un
 * tableau vide ou contenant autre chose n'est PAS un fragment (il retombe sur
 * le chemin JSON cote service, ). */
bool owl_html_value_est_fragment(Value v) {
    if (!IS_ARRAY(v)) return false;
    ObjArray* arr = AS_ARRAY(v);
    if (arr->elements.count == 0) return false;
    for (int i = 0; i < arr->elements.count; i++)
        if (!owl_html_value_est_noeud(arr->elements.values[i])) return false;
    return true;
}

/* Rend un fragment (tableau de HtmlNœud, cf. owl_html_value_est_fragment) en
 * concatenant chaque arbre dans l'ordre, sans enveloppe. Meme contrat memoire
 * que owl_html_render_to_cstr (tampon malloc NUL-termine, APPELANT LIBERE). */
char* owl_html_render_fragment_to_cstr(Value v, size_t* outLen) {
    SB sb; sb_init(&sb);
    ObjArray* arr = AS_ARRAY(v);
    for (int i = 0; i < arr->elements.count; i++)
        html_render_root(AS_INSTANCE(arr->elements.values[i]), &sb);
    size_t n = sb.len;
    char* buf = (char*)malloc(n + 1);
    if (buf != NULL) {
        if (n > 0 && sb.p != NULL) memcpy(buf, sb.p, n);
        buf[n] = '\0';
        if (outLen != NULL) *outLen = n;
    }
    sb_free(&sb);
    return buf;
}

/* ================================================================
 * Type HtmlNœud + template vm.types
 * ================================================================ */

static const char* const ALIAS_HtmlNoeud[] = { "HtmlNode", NULL };

static const OwlField FIELDS_HtmlNoeud[] = {
    {"Balise", NULL, "cha\xc3\xaene", "\"\"",
     "balise de l'element : une valeur baliseHTML (p, div, a...) ou une chaine libre (composant web)",
     "element tag: a baliseHTML value (p, div, a...) or a free-form string (web component)",
     .allowedBase = &E_baliseHTML, .nameEN = "Tag"},
    {"Attributs", NULL, "tableau associatif de cha\xc3\xaenes", "",
     "attributs de l'element (map ordonnee cle-chaine -> valeur-chaine), ex {\"class\":\"x\"}",
     "element attributes (ordered string-key -> string-value map), e.g. {\"class\":\"x\"}",
     .nameEN = "Attributes"},
    {"Enfants", NULL, "tableau", "",
     "contenu de l'element : un HtmlNœud, une chaine (texte echappe) ou un tableau de ces deux-la",
     "element content: an HtmlNode, a string (escaped text) or an array of those two",
     .nameEN = "Children"},
    {0},
};

static const OwlTypeDef HTML_TYPES[] = {
    { .canonical      = "HtmlN\xc5\x93ud",   /* HtmlNœud */
      .canonicalAscii = "HtmlNoeud",
      .aliases        = ALIAS_HtmlNoeud,
      .category       = "HTML",
      .descFR         = "Noeud d'un arbre HTML rendu cote serveur, construit au "
                        "litteral d'accolade : `n est un HtmlNœud = {Balise = p, "
                        "Attributs = {\"class\":\"x\"}, Enfants = [\"Bonjour\"]}`. "
                        "Proprietes : Balise (une valeur baliseHTML ou une chaine "
                        "libre), Attributs (map ordonnee cle->valeur) et Enfants "
                        "(un HtmlNœud, une chaine, ou un tableau aplati des deux). "
                        "HtmlNœudVersChaîne restitue l'arbre en HTML, le texte "
                        "etant echappe par defaut.",
      .descEN         = "Node of a server-rendered HTML tree, built with a brace "
                        "literal: `n is an HtmlNode = {Tag = p, "
                        "Attributes = {\"class\":\"x\"}, Children = [\"Hello\"]}`. "
                        "Properties: Tag (a baliseHTML value or a free-form "
                        "string), Attributes (ordered key->value map) and Children "
                        "(an HtmlNode, a string, or a flattened array of both). "
                        "HtmlNodeToString renders the tree to HTML, text being "
                        "escaped by default.",
      .fields         = FIELDS_HtmlNoeud,
      .coercible      = false,
      .nameEN         = "HtmlNode",
      .genre          = OWL_GENRE_M },   /* un HtmlNœud */
};

/* Template runtime (defaults canon) pour __StructClone. Attributs/Enfants
 * restent Null tant que le litteral ne les pose pas : le rendu ignore un
 * Attributs non-assoc et un Enfants non-conteneur. */
static ObjInstance* build_html_noeud_template(void) {
    ObjString* name = obj_copy_string("HtmlN\xc5\x93ud", 9);  /* "HtmlNœud" = 9 octets */
    vm_push(OBJ_VAL(name));
    ObjInstance* tpl = obj_new_instance(name);
    vm_pop();
    inst_field_set_str  (tpl, "Balise",    "");
    inst_field_set_value(tpl, "Attributs", NIL_VAL);
    inst_field_set_value(tpl, "Enfants",   NIL_VAL);
    return tpl;
}

/* ================================================================
 * Init
 * ================================================================ */

void stdlib_html_init(void) {
    static const OwlParam p_vers_chaine[] = {
        {"noeud", "HtmlN\xc5\x93ud", "noeud HTML a restituer"},
        {0}
    };
    static const OwlSignature sig_vers_chaine[] = {
        {1, p_vers_chaine, "cha\xc3\xaene", "le HTML rendu (texte echappe par defaut)"},
        {0}
    };
    static const OwlParam p_vers_noeud[] = {
        {"html", "cha\xc3\xaene", "le HTML a analyser (mono-racine)"},
        {0}
    };
    static const OwlSignature sig_vers_noeud[] = {
        {1, p_vers_noeud, "HtmlN\xc5\x93ud", "l'arbre HtmlNœud reconstruit"},
        {0}
    };
    static const OwlNativeDef DEFS[] = {
        {
            .canonical  = "HtmlN\xc5\x93udVersCha\xc3\xaene",  /* HtmlNœudVersChaîne */
            .canonicalAscii = "HtmlNoeudVersChaine",
            .nameEN     = "HtmlNodeToString",
            .category   = "HTML",
            .descFR     = "Restitue un HtmlNœud en chaine HTML. Le texte des enfants chaine et les valeurs d'attribut sont echappes par defaut (protection XSS). Une balise vide (img, br, input...) est rendue sans fermeture.",
            .descEN     = "Renders an HtmlNode to an HTML string. Text of string children and attribute values are escaped by default (XSS protection). A void tag (img, br, input...) is rendered without a closing tag.",
            .signatures = sig_vers_chaine,
            .impl       = fn_html_noeud_vers_chaine,
        },
        {
            .canonical  = "Cha\xc3\xaeneVersHtmlN\xc5\x93ud",  /* ChaîneVersHtmlNœud */
            .canonicalAscii = "ChaineVersHtmlNoeud",
            .nameEN     = "StringToHtmlNode",
            .category   = "HTML",
            .descFR     = "Analyse une chaine HTML mono-racine et reconstruit l'arbre HtmlNœud correspondant (aller-retour exact avec HtmlNœudVersChaîne). Le texte et les valeurs d'attribut sont des-echappes. Analyse stricte : un HTML mal-forme (balise non fermee, fermeture non concordante, racine multiple...) pose ErreurDétectée et renvoie un nœud vide.",
            .descEN     = "Parses a single-root HTML string and rebuilds the matching HtmlNode tree (exact round-trip with HtmlNodeToString). Text and attribute values are unescaped. Strict parsing: malformed HTML (unclosed tag, mismatched closing tag, multiple roots...) sets ErreurDétectée and returns an empty node.",
            .signatures = sig_vers_noeud,
            .impl       = fn_chaine_vers_html_noeud,
        },
    };

    owl_registry_register_enums(HTML_ENUMS,
        (int)(sizeof(HTML_ENUMS) / sizeof(HTML_ENUMS[0])));
    owl_registry_register_types(HTML_TYPES,
        (int)(sizeof(HTML_TYPES) / sizeof(HTML_TYPES[0])));
    owl_registry_register_module(DEFS,
        (int)(sizeof(DEFS) / sizeof(DEFS[0])));

    /* Factory interne des attributs (emise par le compilateur). */
    owl_define_native("__HtmlAttrsNew", fn_html_attrs_new, 0);

    /* Template __StructClone : sous le nom canon accentue, le canon ASCII et
     * le nom EN (lookup vm.types insensible casse+accents). */
    ObjInstance* tpl = build_html_noeud_template();
    vm_push(OBJ_VAL(tpl));
    vm_type_register("HtmlN\xc5\x93ud", OBJ_VAL(tpl));
    vm_type_register("HtmlNoeud",       OBJ_VAL(tpl));
    vm_type_register("HtmlNode",        OBJ_VAL(tpl));
    vm_pop();
}
