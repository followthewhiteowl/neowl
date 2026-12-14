// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/*
 * stdlib_docx.c — Type `docDocument` + lecture et generation d'un document
 * Word (.docx, OOXML WordprocessingML). On modelise le document comme une
 * LISTE DE PARAGRAPHES de texte.
 *
 * Un .docx est un ZIP dont la part `word/document.xml` porte le corps du
 * document. DocOuvre depaquette l'archive (miniz), extrait cette part, la
 * parse (libxml2) et en tire un paragraphe par `<w:p>` (texte des runs `<w:t>`
 * concatene). DocAjoute ajoute un paragraphe de texte. DocVersTexte joint les
 * paragraphes par un saut de ligne (LF). DocSauve serialise la liste en .docx
 * (parts minimales : [Content_Types].xml, _rels/.rels,
 * word/_rels/document.xml.rels, word/document.xml), chaque paragraphe rendu
 * `<w:p><w:r><w:t>texte</w:t></w:r></w:p>` ; le texte injecte est echappe XML.
 * DocFerme libere la liste.
 *
 * Robustesse : un fichier absent, un ZIP invalide ou un .docx sans
 * `word/document.xml` ne font jamais planter — DocOuvre pose ErreurDétectée et
 * renvoie un document vide utilisable. Une sauvegarde vers un chemin non
 * ecrivable (ou sans chemin) pose ErreurDétectée et renvoie Faux sans crash.
 *
 *  — remplissage de gabarit : DocOuvre retient la structure source
 * (archive complete + `word/document.xml` brut) en plus des paragraphes.
 * DocRemplace substitue toutes les occurrences d'un texte. Sur un document
 * ouvert d'un fichier, le remplacement se fait DANS le `document.xml` brut
 * retenu (remplacement echappe XML), preservant la mise en forme ; DocSauve
 * repackage alors l'archive d'origine en ne substituant que cette part. Sur un
 * document construit de zero (sans structure source), DocRemplace opere sur les
 * paragraphes en memoire et DocSauve regenere a plat. Limite assumee : le
 * placeholder doit etre d'un seul tenant dans un meme run `<w:t>` ; un marqueur
 * fractionne par Word sur plusieurs runs n'est pas reconnu.
 *
 * Hors-scope : styles (gras, police, couleur), tableaux, images, en-tetes,
 * mot de passe, et la hierarchie docParagraphe/docFragment (lots ulterieurs).
 */

#include "owl_stdlib.h"
#include "owl_registry.h"
#include "owl_os.h"
#define OWL_ERRORS_SKIP_COMPILE_AWARE  /* éviter scanner.h vs windows.h TokenType */
#include "owl_errors.h"
#include "vm.h"
#include "object.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"
#include <libxml/parser.h>
#include <libxml/tree.h>

/* ================================================================
 * Buffer de chaîne extensible (assemblage du texte / du XML)
 * ================================================================ */

typedef struct { char* data; size_t len; size_t cap; } DocBuf;

static void docbuf_append(DocBuf* b, const char* s, size_t n) {
    if (n == 0) return;
    if (b->len + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->len + n + 1) nc *= 2;
        b->data = (char*)realloc(b->data, nc);
        b->cap = nc;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void docbuf_puts(DocBuf* b, const char* s) { docbuf_append(b, s, strlen(s)); }

/* Échappe le texte utilisateur pour un contenu XML (&, <, >). L'UTF-8 brut
 * passe tel quel (aucun octet multibyte n'est l'un de ces caracteres ASCII). */
static void docbuf_put_xml_escaped(DocBuf* b, const char* s) {
    for (const char* p = s; *p; p++) {
        switch (*p) {
            case '&': docbuf_puts(b, "&amp;"); break;
            case '<': docbuf_puts(b, "&lt;");  break;
            case '>': docbuf_puts(b, "&gt;");  break;
            default:  docbuf_append(b, p, 1);  break;
        }
    }
}

/* Remplace TOUTES les occurrences (non chevauchantes) de `needle` dans `hay`
 * par `repl`. Renvoie un buffer C-heap neuf (a liberer par l'appelant). Un
 * `needle` vide ne modifie rien : renvoie une copie de `hay`. */
static char* str_replace_all(const char* hay, const char* needle, const char* repl) {
    size_t nlen = strlen(needle);
    if (nlen == 0) {
        char* copy = (char*)malloc(strlen(hay) + 1);
        strcpy(copy, hay);
        return copy;
    }
    DocBuf b; b.data = NULL; b.len = 0; b.cap = 0;
    const char* p = hay;
    for (;;) {
        const char* hit = strstr(p, needle);
        if (hit == NULL) { docbuf_puts(&b, p); break; }
        docbuf_append(&b, p, (size_t)(hit - p));
        docbuf_puts(&b, repl);
        p = hit + nlen;
    }
    if (b.data == NULL) { b.data = (char*)malloc(1); b.data[0] = '\0'; }
    return b.data;
}

/* Lit `path` integralement en memoire C-heap. Renvoie NULL si illisible. */
static char* docx_read_file_bytes(const char* path, size_t* out_len) {
    FILE* f = owl_fopen(path, "rb");
    if (f == NULL) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char* buf = (char*)malloc((size_t)sz + 1);
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) { free(buf); return NULL; }
    buf[sz] = '\0';
    *out_len = (size_t)sz;
    return buf;
}

/* ================================================================
 * Liste de paragraphes (etat du docDocument)
 * ================================================================ */

static void docdoc_add_para(ObjDocDocument* d, const char* s, size_t n) {
    if (d->count >= d->cap) {
        int nc = d->cap ? d->cap * 2 : 8;
        d->paras = (char**)realloc(d->paras, sizeof(char*) * (size_t)nc);
        d->cap = nc;
    }
    char* copy = (char*)malloc(n + 1);
    memcpy(copy, s, n);
    copy[n] = '\0';
    d->paras[d->count++] = copy;
}

static void docdoc_clear(ObjDocDocument* d) {
    for (int i = 0; i < d->count; i++) free(d->paras[i]);
    free(d->paras);
    d->paras = NULL;
    d->count = 0;
    d->cap   = 0;
}

/* ================================================================
 * Lecture : extraction des paragraphes (WordprocessingML)
 * ================================================================ */

/* Colle le contenu de tous les runs texte `<w:t>` descendant de `node`.
 * libxml2 range le prefixe de namespace a part : node->name = nom local "t". */
static void docx_collect_runs(xmlNode* node, DocBuf* out) {
    for (xmlNode* n = node; n != NULL; n = n->next) {
        if (n->type != XML_ELEMENT_NODE) continue;
        if (xmlStrcmp(n->name, (const xmlChar*)"t") == 0) {
            xmlChar* content = xmlNodeGetContent(n);
            if (content != NULL) {
                docbuf_append(out, (const char*)content, strlen((const char*)content));
                xmlFree(content);
            }
        } else {
            docx_collect_runs(n->children, out);
        }
    }
}

/* Parcourt l'arbre et ajoute un paragraphe par `<w:p>` (texte des runs
 * concatene). Les paragraphes des cellules de tableau (`<w:tc>`) sont inclus —
 * ils vivent sous `<w:p>` eux aussi. On ne reentre pas dans un `<w:p>`
 * (paragraphes non imbriques). */
static void docx_walk_paragraphs(xmlNode* node, ObjDocDocument* d) {
    for (xmlNode* n = node; n != NULL; n = n->next) {
        if (n->type != XML_ELEMENT_NODE) continue;
        if (xmlStrcmp(n->name, (const xmlChar*)"p") == 0) {
            DocBuf b; b.data = NULL; b.len = 0; b.cap = 0;
            docx_collect_runs(n->children, &b);
            docdoc_add_para(d, b.data ? b.data : "", b.len);
            free(b.data);
        } else {
            docx_walk_paragraphs(n->children, d);
        }
    }
}

/* (Re)derive les paragraphes de `d` depuis un `word/document.xml` en memoire.
 * Repart d'une liste vide a chaque appel (DocRemplace reparse apres substitution).
 * Un XML malforme laisse simplement la liste vide. */
static void docx_parse_document_xml(const char* xml, size_t len, ObjDocDocument* d) {
    docdoc_clear(d);
    xmlDoc* doc = xmlReadMemory(xml, (int)len, "document.xml", NULL,
                               XML_PARSE_NOWARNING | XML_PARSE_NOERROR);
    if (doc == NULL) return;
    xmlNode* root = xmlDocGetRootElement(doc);  /* <w:document> */
    if (root != NULL) docx_walk_paragraphs(root->children, d);
    xmlFreeDoc(doc);
}

/* Charge `path`, retient l'archive complete + le `word/document.xml` brut (pour
 * preserver la structure au remplacement) et peuple la liste de paragraphes de
 * `d`. Renvoie false sans rien peupler si : fichier absent/illisible, ZIP
 * invalide ou part `word/document.xml` absente. */
static bool docx_read_into(const char* path, ObjDocDocument* d) {
    size_t alen = 0;
    char* abytes = docx_read_file_bytes(path, &alen);
    if (abytes == NULL) return false;

    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, abytes, alen, 0)) { free(abytes); return false; }

    size_t len = 0;
    void* xml = mz_zip_reader_extract_file_to_heap(&zip, "word/document.xml", &len, 0);
    mz_zip_reader_end(&zip);
    if (xml == NULL) { free(abytes); return false; }

    /* Retient la structure source : archive d'origine + document.xml mutable. */
    d->archiveBytes = abytes;
    d->archiveLen   = alen;
    d->sourceXml    = (char*)malloc(len + 1);
    memcpy(d->sourceXml, xml, len);
    d->sourceXml[len]  = '\0';
    d->sourceXmlLen    = len;
    mz_free(xml);

    docx_parse_document_xml(d->sourceXml, d->sourceXmlLen, d);
    return true;
}

/* ================================================================
 * Generation : serialisation OOXML (.docx minimal)
 * ================================================================ */

static const char DOCX_CONTENT_TYPES[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
    "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
    "</Types>";

static const char DOCX_ROOT_RELS[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
    "</Relationships>";

static const char DOCX_DOC_RELS[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"></Relationships>";

/* Sérialise les paragraphes de `d` vers un .docx sur disque. Renvoie true si
 * OK. Un chemin non ecrivable fait echouer mz_zip_writer_init_file -> false. */
static bool docx_write_file(ObjDocDocument* d, const char* path) {
    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_writer_init_file(&zip, path, 0)) return false;

    DocBuf body; body.data = NULL; body.len = 0; body.cap = 0;
    docbuf_puts(&body, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n");
    docbuf_puts(&body, "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>");
    for (int i = 0; i < d->count; i++) {
        docbuf_puts(&body, "<w:p><w:r><w:t xml:space=\"preserve\">");
        docbuf_put_xml_escaped(&body, d->paras[i] ? d->paras[i] : "");
        docbuf_puts(&body, "</w:t></w:r></w:p>");
    }
    docbuf_puts(&body, "</w:body></w:document>");

    bool ok = true;
    if (ok && !mz_zip_writer_add_mem(&zip, "[Content_Types].xml",
            DOCX_CONTENT_TYPES, strlen(DOCX_CONTENT_TYPES), MZ_DEFAULT_COMPRESSION)) ok = false;
    if (ok && !mz_zip_writer_add_mem(&zip, "_rels/.rels",
            DOCX_ROOT_RELS, strlen(DOCX_ROOT_RELS), MZ_DEFAULT_COMPRESSION)) ok = false;
    if (ok && !mz_zip_writer_add_mem(&zip, "word/_rels/document.xml.rels",
            DOCX_DOC_RELS, strlen(DOCX_DOC_RELS), MZ_DEFAULT_COMPRESSION)) ok = false;
    if (ok && !mz_zip_writer_add_mem(&zip, "word/document.xml",
            body.data ? body.data : "", body.data ? strlen(body.data) : 0,
            MZ_DEFAULT_COMPRESSION)) ok = false;

    if (ok) ok = mz_zip_writer_finalize_archive(&zip);
    mz_zip_writer_end(&zip);
    free(body.data);
    return ok;
}

/* Repackage l'archive d'origine retenue vers `path` : chaque part est recopiee
 * telle quelle, sauf `word/document.xml` substitue par la version courante
 * (modifiee par DocRemplace). Preserve toute la mise en forme / les parts
 * annexes du modele. Renvoie true si OK. */
static bool docx_repackage(ObjDocDocument* d, const char* path) {
    mz_zip_archive src;
    memset(&src, 0, sizeof(src));
    if (!mz_zip_reader_init_mem(&src, d->archiveBytes, d->archiveLen, 0)) return false;

    mz_zip_archive out;
    memset(&out, 0, sizeof(out));
    if (!mz_zip_writer_init_file(&out, path, 0)) { mz_zip_reader_end(&src); return false; }

    bool ok = true;
    mz_uint nfiles = mz_zip_reader_get_num_files(&src);
    for (mz_uint i = 0; i < nfiles && ok; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&src, i, &st)) { ok = false; break; }
        if (strcmp(st.m_filename, "word/document.xml") == 0) {
            if (!mz_zip_writer_add_mem(&out, "word/document.xml",
                    d->sourceXml ? d->sourceXml : "", d->sourceXmlLen,
                    MZ_DEFAULT_COMPRESSION)) ok = false;
        } else {
            /* Recopie la part d'origine sans recompression. */
            if (!mz_zip_writer_add_from_zip_reader(&out, &src, i)) ok = false;
        }
    }

    if (ok) ok = mz_zip_writer_finalize_archive(&out);
    mz_zip_writer_end(&out);
    mz_zip_reader_end(&src);
    return ok;
}

/* ================================================================
 * Natives
 * ================================================================ */

/* Factory interne pour `doc est un docDocument` (document vide writable).
 * Emise par le compilateur, jamais appelee explicitement par l'utilisateur. */
static Value fn_doc_nouveau(int argCount, Value* args) {
    (void)argCount; (void)args;
    return OBJ_VAL(obj_new_doc_document());
}

static Value fn_doc_ouvre(int argCount, Value* args) {
    OWL_REQUIRE_ARG("DocOuvre", "source", 0, IS_STRING(args[0]), "cha\xc3\xaene", NIL_VAL);
    (void)argCount;   /* arg[1] mot de passe optionnel : lecture chiffree hors-scope */
    const char* path = AS_CSTRING(args[0]);

    ObjDocDocument* d = obj_new_doc_document();
    vm_push(OBJ_VAL(d));   /* root pendant la lecture (allocations OWL possibles) */

    if (!docx_read_into(path, d)) {
        /* Fichier absent/illisible, ZIP invalide ou part document.xml absente :
         * garde un document vide utilisable + signale l'erreur. */
        owl_emit_native_error(E_NATIVE_IO_OPEN_FAILURE, "DocOuvre",
                              "path", path,
                              "detail", "document .docx illisible ou incomplet",
                              NULL);
    }

    vm_pop();
    return OBJ_VAL(d);
}

static Value fn_doc_ajoute(int argCount, Value* args) {
    (void)argCount;
    OWL_REQUIRE_ARG("DocAjoute", "document", 0, IS_DOC_DOCUMENT(args[0]),
                    "docDocument", NIL_VAL);
    OWL_REQUIRE_ARG("DocAjoute", "contenu", 1, IS_STRING(args[1]),
                    "cha\xc3\xaene", NIL_VAL);
    ObjDocDocument* d = AS_DOC_DOCUMENT(args[0]);
    ObjString* s = AS_STRING(args[1]);
    docdoc_add_para(d, s->chars, (size_t)s->length);
    /* Le retour WL (docFragment) est hors-scope de ce lot : NIL. */
    return NIL_VAL;
}

/* DocRemplace(doc, cible, remplacement) : remplace toutes les occurrences de
 * `cible` par `remplacement`. Sur un document ouvert d'un fichier, la
 * substitution se fait dans le `document.xml` brut retenu (remplacement echappe
 * XML) puis les paragraphes sont re-derives ; la mise en forme du modele est
 * preservee a la sauvegarde. Sur un document construit de zero, la substitution
 * opere sur les paragraphes en memoire. Un `cible` vide laisse le document
 * inchange. Aucun retour (NIL). */
static Value fn_doc_remplace(int argCount, Value* args) {
    (void)argCount;
    OWL_REQUIRE_ARG("DocRemplace", "document", 0, IS_DOC_DOCUMENT(args[0]),
                    "docDocument", NIL_VAL);
    OWL_REQUIRE_ARG("DocRemplace", "cible", 1, IS_STRING(args[1]),
                    "cha\xc3\xaene", NIL_VAL);
    OWL_REQUIRE_ARG("DocRemplace", "remplacement", 2, IS_STRING(args[2]),
                    "cha\xc3\xaene", NIL_VAL);
    ObjDocDocument* d = AS_DOC_DOCUMENT(args[0]);
    const char* cible = AS_CSTRING(args[1]);
    const char* repl  = AS_CSTRING(args[2]);

    /* Texte a remplacer vide : document inchange (aligne doc WL). */
    if (cible[0] == '\0') return NIL_VAL;

    if (d->sourceXml != NULL) {
        /* Document ouvert d'un fichier : substitue dans le document.xml brut en
         * echappant le remplacement (contenu XML valide), puis re-derive les
         * paragraphes pour que DocVersTexte reflete le nouveau texte. */
        DocBuf esc; esc.data = NULL; esc.len = 0; esc.cap = 0;
        docbuf_put_xml_escaped(&esc, repl);
        char* newxml = str_replace_all(d->sourceXml, cible, esc.data ? esc.data : "");
        free(esc.data);
        free(d->sourceXml);
        d->sourceXml    = newxml;
        d->sourceXmlLen = strlen(newxml);
        docx_parse_document_xml(d->sourceXml, d->sourceXmlLen, d);
    } else {
        /* Document construit de zero : substitue dans les paragraphes memoire. */
        for (int i = 0; i < d->count; i++) {
            char* np = str_replace_all(d->paras[i] ? d->paras[i] : "", cible, repl);
            free(d->paras[i]);
            d->paras[i] = np;
        }
    }
    return NIL_VAL;
}

static Value fn_doc_sauve(int argCount, Value* args) {
    OWL_REQUIRE_ARG("DocSauve", "document", 0, IS_DOC_DOCUMENT(args[0]),
                    "docDocument", BOOL_VAL(false));
    ObjDocDocument* d = AS_DOC_DOCUMENT(args[0]);

    /* Chemin requis : un document construit (ou lu par le lot 1) ne retient pas
     * de chemin d'origine. Absent -> erreur propre + Faux. */
    if (argCount < 2 || !IS_STRING(args[1])) {
        owl_emit_native_error(E_NATIVE_ARG_MISSING, "DocSauve",
                              "arg", "chemin", NULL);
        return BOOL_VAL(false);
    }
    const char* path = AS_CSTRING(args[1]);

    /* Structure source presente -> repackage l'original (mise en forme
     * preservee). Sinon -> serialisation a plat du document construit. */
    bool ok = (d->archiveBytes != NULL) ? docx_repackage(d, path)
                                        : docx_write_file(d, path);
    if (!ok) {
        owl_emit_native_error(E_NATIVE_IO_FAILURE, "DocSauve",
                              "path", path,
                              "detail", "chemin non ecrivable",
                              NULL);
        return BOOL_VAL(false);
    }
    return BOOL_VAL(true);
}

static Value fn_doc_vers_texte(int argCount, Value* args) {
    (void)argCount;
    OWL_REQUIRE_ARG("DocVersTexte", "document", 0, IS_DOC_DOCUMENT(args[0]),
                    "docDocument", NIL_VAL);
    ObjDocDocument* d = AS_DOC_DOCUMENT(args[0]);
    DocBuf b; b.data = NULL; b.len = 0; b.cap = 0;
    for (int i = 0; i < d->count; i++) {
        if (i > 0) docbuf_append(&b, "\n", 1);
        const char* p = d->paras[i] ? d->paras[i] : "";
        docbuf_append(&b, p, strlen(p));
    }
    Value v = OBJ_VAL(obj_copy_string(b.data ? b.data : "", (int)b.len));
    free(b.data);
    return v;
}

static Value fn_doc_ferme(int argCount, Value* args) {
    (void)argCount;
    OWL_REQUIRE_ARG("DocFerme", "document", 0, IS_DOC_DOCUMENT(args[0]),
                    "docDocument", NIL_VAL);
    ObjDocDocument* d = AS_DOC_DOCUMENT(args[0]);
    docdoc_clear(d);  /* double-fermeture : liste deja vide, sans effet */
    free(d->archiveBytes); d->archiveBytes = NULL; d->archiveLen = 0;
    free(d->sourceXml);    d->sourceXml    = NULL; d->sourceXmlLen = 0;
    return NIL_VAL;
}

/* ================================================================
 * Enregistrement registry
 * ================================================================ */

/* docDocument est un handle opaque : aucune propriete membre exposee (le texte
 * s'obtient par DocVersTexte, pas par `..`). Donc `.fields = NULL`, comme
 * zipArchive / xlsDocument. `defaultFactoryNative` fournit une instance fraiche
 * writable a chaque declaration `doc est un docDocument`. */
static const OwlTypeDef DOCX_TYPES[] = {
    { .canonical      = "docDocument",
      .canonicalAscii = "docDocument",
      .category       = "Traitement de texte",
      .descFR         = "Document Word (.docx). Ouvert en lecture par DocOuvre ou "
                        "construit de zero : DocAjoute ajoute un paragraphe de texte, "
                        "DocVersTexte restitue le texte, DocSauve ecrit le fichier.",
      .descEN         = "Word document (.docx). Opened for reading with DocOpen or "
                        "built from scratch: DocAdd appends a text paragraph, "
                        "DocToText returns the text, DocSave writes the file.",
      .fields         = NULL,
      .coercible      = false,
      .hasDefault     = true,
      .defaultValue   = NIL_VAL,
      .nameEN         = "docDocument",
      .genre          = OWL_GENRE_M,
      .defaultFactoryNative = "__DocNouveau" },
};

static const OwlParam p_ouvre[] = {
    {"source",     "cha\xc3\xaene", "Chemin du fichier .docx à ouvrir"},
    {"motDePasse", "cha\xc3\xaene", "Mot de passe (optionnel)"},
    {NULL, NULL, NULL}
};
static const OwlParam p_ouvre1[] = {
    {"source", "cha\xc3\xaene", "Chemin du fichier .docx à ouvrir"},
    {NULL, NULL, NULL}
};
static const OwlParam p_doc_only[] = {
    {"document", "docDocument", "Document"},
    {NULL, NULL, NULL}
};
static const OwlParam p_ajoute[] = {
    {"document", "docDocument", "Document cible"},
    {"contenu",  "cha\xc3\xaene", "Texte du paragraphe à ajouter"},
    {NULL, NULL, NULL}
};
static const OwlParam p_remplace[] = {
    {"document",     "docDocument", "Document cible"},
    {"cible",        "cha\xc3\xaene", "Texte à remplacer"},
    {"remplacement", "cha\xc3\xaene", "Texte de remplacement"},
    {NULL, NULL, NULL}
};
static const OwlParam p_sauve[] = {
    {"document", "docDocument", "Document à sauvegarder"},
    {"chemin",   "cha\xc3\xaene", "Chemin du fichier .docx à écrire"},
    {NULL, NULL, NULL}
};
static const OwlParam p_sauve1[] = {
    {"document", "docDocument", "Document à sauvegarder"},
    {NULL, NULL, NULL}
};

static const OwlSignature sig_ouvre[] = {
    {1, p_ouvre1, "docDocument", "Document ouvert"},
    {2, p_ouvre,  "docDocument", "Document ouvert"},
    {0}
};
static const OwlSignature sig_vers_texte[] = {
    {1, p_doc_only, "cha\xc3\xaene", "Texte du document (vide si aucun paragraphe)"}, {0}
};
static const OwlSignature sig_ferme[] = {
    {1, p_doc_only, "", "Aucun retour"}, {0}
};
static const OwlSignature sig_ajoute[] = {
    {2, p_ajoute, "", "Aucun retour"}, {0}
};
static const OwlSignature sig_remplace[] = {
    {3, p_remplace, "", "Aucun retour"}, {0}
};
static const OwlSignature sig_sauve[] = {
    {1, p_sauve1, "bool\xc3\xa9""en", "Vrai si la sauvegarde a réussi"},
    {2, p_sauve,  "bool\xc3\xa9""en", "Vrai si la sauvegarde a réussi"},
    {0}
};

static const OwlNativeDef DEFS[] = {
    { .canonical="DocOuvre", .nameEN="DocOpen", .category="Traitement de texte",
      .descFR="Ouvre un document Word (.docx) en lecture et en extrait le texte.",
      .descEN="Opens a Word document (.docx) for reading and extracts its text.",
      .signatures=sig_ouvre, .impl=fn_doc_ouvre },
    { .canonical="DocAjoute", .nameEN="DocAdd", .category="Traitement de texte",
      .descFR="Ajoute un paragraphe de texte à la fin du document.",
      .descEN="Appends a text paragraph to the end of the document.",
      .signatures=sig_ajoute, .impl=fn_doc_ajoute },
    { .canonical="DocRemplace", .nameEN="DocReplace", .category="Traitement de texte",
      .descFR="Remplace toutes les occurrences d'un texte par un autre. Sur un modèle "
              "ouvert d'un fichier, la mise en forme est préservée ; le texte à "
              "remplacer doit être d'un seul tenant (non fractionné).",
      .descEN="Replaces every occurrence of a text with another. On a template opened "
              "from a file, formatting is preserved; the text to replace must be "
              "contiguous (not split across runs).",
      .signatures=sig_remplace, .impl=fn_doc_remplace },
    { .canonical="DocSauve", .nameEN="DocSave", .category="Traitement de texte",
      .descFR="Enregistre le document au format .docx au chemin indiqué. Renvoie Vrai si réussi.",
      .descEN="Saves the document as a .docx file at the given path. Returns True on success.",
      .signatures=sig_sauve, .impl=fn_doc_sauve },
    { .canonical="DocVersTexte", .nameEN="DocToText", .category="Traitement de texte",
      .descFR="Renvoie le texte du document : paragraphes séparés par un saut de ligne.",
      .descEN="Returns the document text: paragraphs separated by a line break.",
      .signatures=sig_vers_texte, .impl=fn_doc_vers_texte },
    { .canonical="DocFerme", .nameEN="DocClose", .category="Traitement de texte",
      .descFR="Ferme le document et libère sa mémoire.",
      .descEN="Closes the document and releases its memory.",
      .signatures=sig_ferme, .impl=fn_doc_ferme },
};

void stdlib_docx_init(void) {
    owl_registry_register_types(DOCX_TYPES,
        (int)(sizeof(DOCX_TYPES) / sizeof(DOCX_TYPES[0])));
    owl_registry_register_module(DEFS,
        (int)(sizeof(DEFS) / sizeof(DEFS[0])));
    /* Factory de declaration `doc est un docDocument` (document frais writable). */
    owl_define_native("__DocNouveau", fn_doc_nouveau, 0);
}
