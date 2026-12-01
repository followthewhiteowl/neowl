// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
#ifndef owl_html_tag_vocab_h
#define owl_html_tag_vocab_h

#include <string.h>

/* ================================================================
 * Vocabulaire baliseHTML — noms de balises HTML5 standard.
 *
 * Source UNIQUE partagee entre :
 *   - le runtime (stdlib_html.c) : valeurs de l'enum baliseHTML, rendu.
 *   - le formatter (formatter.c) : canon de la valeur Balise/Tag d'un
 *     HtmlNœud vers la forme literale minuscule, pas vers un symbole
 *     homonyme du registre (style->Style type, body->Body...).
 *
 * Les valeurs sont auto-valuees (le nom EST la valeur), minuscule literale.
 * Vocabulaire W3C externe fige, exempte des invariants bilingues.
 *
 * Header-only data : chaque unite de traduction obtient sa propre copie de
 * la table (tableau `static const`), ce qui evite toute dependance de lien
 * entre owl.exe (runtime) et owl-lsp.exe (formatter sans runtime) tout en
 * gardant une graphie unique en source.
 * ================================================================ */

static const char* const OWL_HTML_TAG_VOCAB[] = {
    /* Racine / meta */
    "html", "head", "body", "title", "base", "link", "meta", "style",
    /* Sections */
    "address", "article", "aside", "footer", "header",
    "h1", "h2", "h3", "h4", "h5", "h6", "hgroup", "main", "nav", "section",
    "search",
    /* Texte bloc */
    "blockquote", "dd", "div", "dl", "dt", "figcaption", "figure", "hr",
    "li", "menu", "ol", "p", "pre", "ul",
    /* Texte inline */
    "a", "abbr", "b", "bdi", "bdo", "br", "cite", "code", "data", "dfn",
    "em", "i", "kbd", "mark", "q", "rp", "rt", "ruby", "s", "samp", "small",
    "span", "strong", "sub", "sup", "time", "u", "var", "wbr",
    /* Image / media */
    "area", "audio", "img", "map", "track", "video",
    /* Embarque */
    "embed", "iframe", "object", "picture", "source", "svg", "math",
    /* Edition */
    "del", "ins",
    /* Tableaux */
    "caption", "col", "colgroup", "table", "tbody", "td", "tfoot", "th",
    "thead", "tr",
    /* Formulaires */
    "button", "datalist", "fieldset", "form", "input", "label", "legend",
    "meter", "optgroup", "option", "output", "progress", "select", "textarea",
    /* Interactif */
    "details", "dialog", "summary",
    /* Script / composants */
    "canvas", "noscript", "script", "slot", "template",
    NULL
};

/* Appartenance (casse-insensible) d'un nom au vocabulaire ci-dessus. Partage par
 * le compilateur : accepter en forme nue, dans la position valeur de Balise/Tag
 * d'un litteral HtmlNœud, un token dont le texte est une balise connue meme quand
 * le scanner en fait un mot-cle (table, label, input, button, time, object...) et
 * non un identifiant. Le reste du bloc (capture du texte brut + garde balise vide)
 * opere ensuite independamment du type de token. */
static inline int html_tag_vocab_contains(const char* name, int len) {
    if (name == NULL || len <= 0) return 0;
    for (const char* const* t = OWL_HTML_TAG_VOCAB; *t != NULL; t++)
        if ((int)strlen(*t) == len && strncasecmp(*t, name, (size_t)len) == 0)
            return 1;
    return 0;
}

#endif
