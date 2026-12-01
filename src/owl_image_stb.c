// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* owl_image_stb.c — Implémentation du runtime image basée sur stb_image.
 *
 * En I.0, on pose juste la struct OwlImage et les helpers d'allocation.
 * Le chargement/save (stb_image_load, stbi_write_png) arrive en I.1.
 * Pixel access (lot I.2), dessin (I.3), transformations (I.4), effets
 * (I.5), SVG (I.6), HEIC (I.7), intégration GUI (I.8) suivent.
 */

#include "owl_image.h"

/* stb_image / stb_image_write : header-only, public domain, vendorisés
 * dans vendor/stb/. On force l'implémentation inline ici.
 *
 * OWL stocke les chemins en UTF-8. Sur Windows, stb ouvre sinon les
 * fichiers en narrow via la code page ANSI : un chemin accentué devient
 * mojibake et le fichier atterrit sous un mauvais nom (ou est introuvable
 * au chargement). Ces macros routent les fopen internes de stb vers
 * MultiByteToWideChar(CP_UTF8) + _wfopen — même traitement que les natives
 * fichier. Elles DOIVENT précéder les includes stb (seule unité à définir
 * les IMPLEMENTATION, donc pas de risque d'ODR). */
#ifdef _WIN32
#define STBI_WINDOWS_UTF8
#define STBIW_WINDOWS_UTF8
#endif
#define STB_IMAGE_IMPLEMENTATION
/* NB: STBI_NO_STDIO est defini = stbi_load disabled. Pour avoir
 * stbi_load(path, ...) on NE definit PAS la macro. */
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

/* Note : on ne définit PAS STBTT_STATIC. Avec static, stb_truetype.h
 * déclare toutes ses fonctions en static, ce qui déclenche
 * `unused-function` sous `-Werror` pour les fonctions de la lib
 * qu'on n'utilise pas (stbtt_GetCodepointShape, etc.). En linkage
 * externe, seules les fonctions effectivement référencées sont
 * conservées par le linker. */
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

/* nanosvg + rasterizer (Lot I.6). Header-only, public domain. On
 * neutralise quelques warnings de lib externes (signed/unsigned,
 * fonctions non utilisées, faux positifs sur initialisation). */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#define NANOSVG_IMPLEMENTATION
#define NANOSVG_ALL_COLOR_KEYWORDS
#include "nanosvg.h"
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvgrast.h"
#pragma GCC diagnostic pop

/* libwebp (décodeur) — stb ne gère pas le WEBP. On branche le décodeur
 * vendoré pour couvrir ce format de fichier. Décodage seul (RGBA8). */
#include "webp/decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* Ouverture binaire d'un chemin UTF-8, Windows-safe. stb (raster) gère déjà
 * ses chemins via STB*_WINDOWS_UTF8 ci-dessus, mais nanosvg (SVG) et le
 * chargement de police passent par un fopen explicite qu'il faut router nous-
 * mêmes. Sur Windows : MultiByteToWideChar(CP_UTF8) + _wfopen pour toucher le
 * vrai nom disque. Ailleurs : les chemins narrow sont déjà UTF-8, pass-through. */
#ifdef _WIN32
#include <wchar.h>
#ifndef CP_UTF8
#define CP_UTF8 65001
#endif
__declspec(dllimport) int __stdcall MultiByteToWideChar(unsigned int cp, unsigned long flags,
                                                        const char* in, int inLen,
                                                        wchar_t* out, int outLen);
static FILE* owl_image_fopen_rb(const char* path) {
    int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t* wp = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (!wp) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, n) <= 0) { free(wp); return NULL; }
    FILE* f = _wfopen(wp, L"rb");
    free(wp);
    return f;
}
#else
static FILE* owl_image_fopen_rb(const char* path) {
    return fopen(path, "rb");
}
#endif

struct OwlImage {
    int            width;
    int            height;
    uint8_t*       pixels;     /* RGBA8 row-major top-down, NULL si invalide */
    OwlImageColor  fillColor;
    double         drawScale;
    /* Drawing state (Lot I.3a) — stylo + fond, attachés à chaque image. */
    OwlImageColor  pen_color;     /* couleur du trait */
    int            pen_style;     /* OwlPenStyle (0=plein) */
    int            pen_width;     /* largeur en pixels (>=1) */
    int            pen_opacity;   /* 0..255 */
    bool           pen_set;       /* dStylo appelé au moins une fois (canon : trait opt-in) */
    OwlImageColor  fond_color;    /* couleur du fond */
    int            fond_style;    /* OWL_FOND_PLEIN/TRANSPARENT/HACHURE */
    int            fond_hatch;    /* 0..5 (cf doc dFond) */
    int            fond_opacity;  /* 0..255 */
    /* Police courante (Lot I.3e). NULL si aucune police chargée. */
    uint8_t*       font_data;     /* buffer TTF/OTF copié, possédé (chemin mémoire
                                   * direct). NULL quand la police vient du cache
                                   * partagé (font_cache_id != 0) : le buffer est
                                   * alors possédé par le cache, jamais libéré ici. */
    int            font_data_size;
    stbtt_fontinfo font_info;
    bool           font_inited;
    int            font_point_size;  /* taille en points */
    int            font_attrs;       /* combinaison OwlFontAttr */
    /*  — identifiant de l'entrée de cache de police réutilisée par
     * cette image (0 = aucune, ou police venue d'un buffer mémoire direct).
     * Stable pour une même (chemin, taille, attributs) : prouve qu'un rendu
     * répété (frame après frame) ne re-parse pas le TTF. */
    int            font_cache_id;
};

/* ================================================================
 * INTERNAL HELPERS
 * ================================================================ */

static inline void color_to_rgba8(OwlImageColor c, uint8_t out[4]) {
    /* Encoding 0xAABBGGRR : compat canon Couleur (BGR 24-bit + alpha en haut).
     * On extrait vers RGBA8 ordonné R,G,B,A pour le buffer interne. */
    out[0] = (uint8_t)(c & 0xFF);          /* R = byte bas */
    out[1] = (uint8_t)((c >> 8) & 0xFF);   /* G */
    out[2] = (uint8_t)((c >> 16) & 0xFF);  /* B */
    out[3] = (uint8_t)((c >> 24) & 0xFF);  /* A */
}

static inline OwlImageColor rgba8_to_color(const uint8_t in[4]) {
    return (OwlImageColor)in[0]
         | ((OwlImageColor)in[1] << 8)
         | ((OwlImageColor)in[2] << 16)
         | ((OwlImageColor)in[3] << 24);
}

static void fill_pixels(uint8_t* buf, int count, OwlImageColor color) {
    uint8_t rgba[4];
    color_to_rgba8(color, rgba);
    for (int i = 0; i < count; i++) {
        buf[i * 4 + 0] = rgba[0];
        buf[i * 4 + 1] = rgba[1];
        buf[i * 4 + 2] = rgba[2];
        buf[i * 4 + 3] = rgba[3];
    }
}

/* ================================================================
 * ALLOCATION / RESIZE
 * ================================================================ */

OwlImage* owl_image_new_empty(void) {
    OwlImage* img = (OwlImage*)calloc(1, sizeof(OwlImage));
    if (!img) return NULL;
    img->width = 0;
    img->height = 0;
    img->pixels = NULL;
    /* Couleur de remplissage par défaut : Blanc opaque (cohérent canon
     * où `Blanc` = 0xFFFFFF en BGR — alpha 0xFF ajouté pour opaque). */
    img->fillColor = 0xFFFFFFFFu;
    img->drawScale = 1.0;
    /* Drawing state defaults (Lot I.3a) :
     *   stylo : Noir 1px plein opaque
     *   fond  : Blanc plein opaque                                       */
    img->pen_color    = 0xFF000000u;  /* Noir opaque */
    img->pen_style    = 0;            /* OWL_PEN_STYLE_PLEIN */
    img->pen_width    = 1;
    img->pen_opacity  = 255;
    img->pen_set      = false;        /* canon : trait opt-in tant que dStylo non appelé */
    img->fond_color   = 0xFFFFFFFFu;  /* Blanc opaque */
    img->fond_style   = 0;            /* OWL_FOND_PLEIN */
    img->fond_hatch   = 0;
    img->fond_opacity = 255;
    return img;
}

OwlImage* owl_image_new(int width, int height, OwlImageColor fillColor) {
    OwlImage* img = owl_image_new_empty();
    if (!img) return NULL;
    img->fillColor = fillColor;
    if (width > 0 && height > 0) {
        owl_image_resize(img, width, height);
    }
    return img;
}

/*  — Adopte un buffer RGBA8 externe (typiquement venu d'un grab
 * Qt converti en Format_RGBA8888, qui produit exactement le meme byte
 * layout que notre stockage interne : R, G, B, A par pixel). On copie
 * dans un buffer alloue par malloc pour rester compatible free(). */
OwlImage* owl_image_new_from_rgba(int width, int height, const uint8_t* rgba) {
    if (!rgba || width <= 0 || height <= 0) return NULL;
    OwlImage* img = owl_image_new_empty();
    if (!img) return NULL;
    size_t bytes = (size_t)width * (size_t)height * 4;
    uint8_t* pixels = (uint8_t*)malloc(bytes);
    if (!pixels) { free(img); return NULL; }
    memcpy(pixels, rgba, bytes);
    img->width  = width;
    img->height = height;
    img->pixels = pixels;
    return img;
}

/*  — libere buffer pixels + police + struct. Calque exactement les
 * buffers possedes par OwlImage (pixels via malloc, font_data via malloc dans
 * set_font_*) ; la struct est calloc'ee dans owl_image_new_empty. Le GC ne
 * possede jamais l'OwlImage* directement (il gere l'ObjInstance wrapper qui
 * stocke le pointeur en _ptr), donc appeler ceci sur une image transitoire
 * non-wrappee ne cree pas de double-free. */
void owl_image_free(OwlImage* img) {
    if (!img) return;
    free(img->pixels);
    free(img->font_data);
    free(img);
}

void owl_image_resize(OwlImage* img, int newWidth, int newHeight) {
    if (!img) return;
    if (newWidth < 0)  newWidth  = 0;
    if (newHeight < 0) newHeight = 0;

    /* Cas dégradés : passe à invalide. */
    if (newWidth == 0 || newHeight == 0) {
        free(img->pixels);
        img->pixels = NULL;
        img->width = newWidth;
        img->height = newHeight;
        return;
    }

    size_t newBytes = (size_t)newWidth * (size_t)newHeight * 4;
    uint8_t* newPixels = (uint8_t*)malloc(newBytes);
    if (!newPixels) return;  /* OOM — silent, image inchangée */

    /* Pré-remplissage avec couleur de remplissage. */
    fill_pixels(newPixels, newWidth * newHeight, img->fillColor);

    /* Si une image existait, copier la zone commune (top-left). */
    if (img->pixels && img->width > 0 && img->height > 0) {
        int copyW = (img->width  < newWidth)  ? img->width  : newWidth;
        int copyH = (img->height < newHeight) ? img->height : newHeight;
        for (int y = 0; y < copyH; y++) {
            const uint8_t* src = img->pixels + (size_t)y * img->width * 4;
            uint8_t* dst = newPixels + (size_t)y * newWidth * 4;
            memcpy(dst, src, (size_t)copyW * 4);
        }
    }

    free(img->pixels);
    img->pixels = newPixels;
    img->width = newWidth;
    img->height = newHeight;
}

/* ================================================================
 * GETTERS
 * ================================================================ */

int  owl_image_width(const OwlImage* img)  { return img ? img->width : 0; }
int  owl_image_height(const OwlImage* img) { return img ? img->height : 0; }

bool owl_image_valid(const OwlImage* img) {
    return img && img->pixels != NULL && img->width > 0 && img->height > 0;
}

bool owl_image_has_alpha(const OwlImage* img) {
    /* Stockage interne RGBA8 -> on a toujours un canal alpha disponible
     * dès qu'une image est valide (8 bits dédiés au transparent). */
    return owl_image_valid(img);
}

int owl_image_bits_per_pixel(const OwlImage* img) {
    return owl_image_valid(img) ? 32 : 0;
}

OwlImageColor owl_image_fill_color(const OwlImage* img) {
    return img ? img->fillColor : 0xFFFFFFFFu;
}

void owl_image_set_fill_color(OwlImage* img, OwlImageColor color) {
    if (img) img->fillColor = color;
}

double owl_image_draw_scale(const OwlImage* img) {
    return img ? img->drawScale : 1.0;
}

void owl_image_set_draw_scale(OwlImage* img, double scale) {
    if (img) img->drawScale = scale;
}

/* ================================================================
 * PIXEL ACCESS (utilisé en I.2, posé ici pour cohérence)
 * ================================================================ */

OwlImageColor owl_image_get_pixel(const OwlImage* img, int x, int y) {
    if (!owl_image_valid(img)) return 0;
    if (x < 0 || y < 0 || x >= img->width || y >= img->height) return 0;
    const uint8_t* p = img->pixels + ((size_t)y * img->width + x) * 4;
    return rgba8_to_color(p);
}

void owl_image_set_pixel(OwlImage* img, int x, int y, OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    if (x < 0 || y < 0 || x >= img->width || y >= img->height) return;
    uint8_t* p = img->pixels + ((size_t)y * img->width + x) * 4;
    color_to_rgba8(color, p);
}

/*  : owl_image_blend_pixel definie plus bas, apres plot_blend
 * (static, file-local) auquel elle delegue. */

const uint8_t* owl_image_pixels(const OwlImage* img) {
    return img ? img->pixels : NULL;
}

/* ================================================================
 * LOAD (Lot I.1)
 *
 * stb_image décode PNG, JPEG, BMP, GIF (1er frame), TGA, PSD, PIC, PNM.
 * Le WEBP, non géré par stb, passe par le décodeur libwebp vendoré.
 * On force le décodage en RGBA8 pour cohérence avec le storage interne.
 * Retourne NULL en cas d'échec (fichier absent, format non reconnu,
 * fichier corrompu) — le caller décide quoi en faire.
 * ================================================================ */

/* WEBP : stb ne décode pas ce format. On détecte la signature RIFF....WEBP
 * sur les 12 premiers octets, puis on décode en RGBA8 via libwebp. Retourne
 * NULL si le fichier n'est pas un webp (le caller retombe sur stb) OU si le
 * décodage échoue (même contrat d'échec NULL que stb). */
static OwlImage* owl_image_load_webp_file(const char* path) {
    FILE* fp = owl_image_fopen_rb(path);
    if (!fp) return NULL;
    unsigned char hdr[12];
    size_t got = fread(hdr, 1, sizeof(hdr), fp);
    if (got < sizeof(hdr) ||
        memcmp(hdr, "RIFF", 4) != 0 ||
        memcmp(hdr + 8, "WEBP", 4) != 0) {
        fclose(fp);
        return NULL;   /* pas un webp : le caller essaiera stb */
    }
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz <= 0) { fclose(fp); return NULL; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    uint8_t* bytes = (uint8_t*)malloc((size_t)sz);
    if (!bytes) { fclose(fp); return NULL; }
    size_t rd = fread(bytes, 1, (size_t)sz, fp);
    fclose(fp);
    if (rd != (size_t)sz) { free(bytes); return NULL; }

    int w = 0, h = 0;
    uint8_t* rgba = WebPDecodeRGBA(bytes, (size_t)sz, &w, &h);
    free(bytes);
    if (!rgba) return NULL;
    /* Le buffer libwebp DOIT être libéré par WebPFree (allocateur distinct) ;
     * owl_image_new_from_rgba copie dans un buffer malloc adopté par OwlImage. */
    OwlImage* img = owl_image_new_from_rgba(w, h, rgba);
    WebPFree(rgba);
    return img;
}

OwlImage* owl_image_load_from_file(const char* path) {
    if (!path) return NULL;

    OwlImage* webp = owl_image_load_webp_file(path);
    if (webp) return webp;

    int w = 0, h = 0, channels = 0;
    /* Force 4 channels (RGBA8) — stb convertit si nécessaire. */
    uint8_t* data = stbi_load(path, &w, &h, &channels, 4);
    if (!data) return NULL;
    if (w <= 0 || h <= 0) { stbi_image_free(data); return NULL; }

    OwlImage* img = owl_image_new_empty();
    if (!img) { stbi_image_free(data); return NULL; }
    /* Buffer stb alloué via malloc compatible avec free, donc on peut
     * l'adopter directement dans img->pixels. */
    img->width = w;
    img->height = h;
    img->pixels = data;
    return img;
}

/* SVG rasterisation (Lot I.6). nanosvg parse le DOM SVG, nanosvgrast
 * rasterise en RGBA8. Le buffer pixels produit est compatible avec
 * notre stockage interne, on l'adopte directement. */
OwlImage* owl_image_load_from_svg_file(const char* path,
                                       int target_w, int target_h) {
    if (!path) return NULL;
    /* Parse à 96 DPI standard. On lit le fichier nous-mêmes (fopen wide sur
     * Windows) au lieu de nsvgParseFromFile qui ouvrirait en narrow : nsvgParse
     * consomme un buffer mutable NUL-terminé. */
    FILE* fp = owl_image_fopen_rb(path);
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return NULL; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    char* svg_src = (char*)malloc((size_t)sz + 1);
    if (!svg_src) { fclose(fp); return NULL; }
    size_t rd = fread(svg_src, 1, (size_t)sz, fp);
    fclose(fp);
    if (rd != (size_t)sz) { free(svg_src); return NULL; }
    svg_src[sz] = '\0';
    NSVGimage* svg = nsvgParse(svg_src, "px", 96.0f);
    free(svg_src);
    if (!svg) return NULL;
    if (svg->width <= 0 || svg->height <= 0) {
        nsvgDelete(svg);
        return NULL;
    }

    int w = target_w > 0 ? target_w : (int)(svg->width  + 0.5f);
    int h = target_h > 0 ? target_h : (int)(svg->height + 0.5f);
    if (w <= 0) w = 1;
    if (h <= 0) h = 1;

    /* Échelle préservant les proportions si target_w/h sont fournis
     * différents du ratio SVG. On utilise min(w/W, h/H) et on centre. */
    float scale = 1.0f;
    int draw_w = w, draw_h = h;
    int offset_x = 0, offset_y = 0;
    if (target_w > 0 || target_h > 0) {
        float sx = (float)w / svg->width;
        float sy = (float)h / svg->height;
        scale = sx < sy ? sx : sy;
        draw_w = (int)(svg->width  * scale + 0.5f);
        draw_h = (int)(svg->height * scale + 0.5f);
        offset_x = (w - draw_w) / 2;
        offset_y = (h - draw_h) / 2;
    }

    NSVGrasterizer* rast = nsvgCreateRasterizer();
    if (!rast) { nsvgDelete(svg); return NULL; }

    /* Le buffer destination doit faire w * h * 4 bytes. nanosvgrast
     * rasterise en RGBA8 row-major, qui est notre format interne. */
    size_t bytes = (size_t)w * (size_t)h * 4;
    uint8_t* pixels = (uint8_t*)calloc(1, bytes);
    if (!pixels) {
        nsvgDeleteRasterizer(rast);
        nsvgDelete(svg);
        return NULL;
    }
    nsvgRasterize(rast, svg, (float)offset_x, (float)offset_y, scale,
                  pixels, w, h, w * 4);
    nsvgDeleteRasterizer(rast);
    nsvgDelete(svg);

    OwlImage* img = owl_image_new_empty();
    if (!img) { free(pixels); return NULL; }
    img->width = w;
    img->height = h;
    img->pixels = pixels;
    return img;
}

/* ================================================================
 * SAVE (Lot I.1)
 *
 * stb_image_write supporte PNG (lossless RGBA), JPEG (lossy RGB-only),
 * BMP (RGB ou RGBA selon version). Pour JPEG, alpha ignoré.
 * Retourne true si OK, false sinon (path invalide, OOM, etc.).
 * ================================================================ */

bool owl_image_save_png(const OwlImage* img, const char* path) {
    if (!owl_image_valid(img) || !path) return false;
    /* stride en bytes par ligne = width * 4 (RGBA8). */
    int rc = stbi_write_png(path, img->width, img->height, 4,
                            img->pixels, img->width * 4);
    return rc != 0;
}

bool owl_image_save_jpeg(const OwlImage* img, const char* path, int quality) {
    if (!owl_image_valid(img) || !path) return false;
    if (quality < 1)   quality = 1;
    if (quality > 100) quality = 100;
    /* stb_image_write accepte 4 channels mais ignore l'alpha pour JPEG. */
    int rc = stbi_write_jpg(path, img->width, img->height, 4,
                            img->pixels, quality);
    return rc != 0;
}

bool owl_image_save_bmp(const OwlImage* img, const char* path) {
    if (!owl_image_valid(img) || !path) return false;
    int rc = stbi_write_bmp(path, img->width, img->height, 4, img->pixels);
    return rc != 0;
}

bool owl_image_save_png_with_transparent(const OwlImage* img, const char* path,
                                         OwlImageColor transparentBGR) {
    if (!owl_image_valid(img) || !path) return false;
    /* Copie temporaire pour ne pas muter l'image source. Comparaison en
     * (R, G, B) seulement (alpha ignoré côté transparentBGR). */
    size_t bytes = (size_t)img->width * (size_t)img->height * 4;
    uint8_t* copy = (uint8_t*)malloc(bytes);
    if (!copy) return false;
    memcpy(copy, img->pixels, bytes);

    uint8_t targetR, targetG, targetB;
    {
        uint8_t rgba[4];
        color_to_rgba8((OwlImageColor)transparentBGR & 0x00FFFFFFu, rgba);
        targetR = rgba[0];
        targetG = rgba[1];
        targetB = rgba[2];
    }
    int total = img->width * img->height;
    for (int i = 0; i < total; i++) {
        if (copy[i * 4 + 0] == targetR &&
            copy[i * 4 + 1] == targetG &&
            copy[i * 4 + 2] == targetB) {
            copy[i * 4 + 3] = 0;  /* alpha = transparent */
        }
    }
    int rc = stbi_write_png(path, img->width, img->height, 4,
                            copy, img->width * 4);
    free(copy);
    return rc != 0;
}

/* ================================================================
 * DRAWING STATE (Lot I.3a)
 * ================================================================ */

void owl_image_set_pen(OwlImage* img, OwlImageColor color,
                       int style, int width, int opacity) {
    if (!img) return;
    img->pen_color   = color;
    img->pen_style   = style;
    if (width < 1) width = 1;
    img->pen_width   = width;
    if (opacity < 0)   opacity = 0;
    if (opacity > 255) opacity = 255;
    img->pen_opacity = opacity;
    img->pen_set     = true;
}

OwlImageColor owl_image_pen_color(const OwlImage* img) {
    return img ? img->pen_color : 0xFF000000u;
}
int owl_image_pen_width(const OwlImage* img)   { return img ? img->pen_width   : 1; }
int owl_image_pen_style(const OwlImage* img)   { return img ? img->pen_style   : 0; }
int owl_image_pen_opacity(const OwlImage* img) { return img ? img->pen_opacity : 255; }
bool owl_image_pen_is_set(const OwlImage* img) { return img ? img->pen_set     : false; }

void owl_image_set_fond(OwlImage* img, OwlImageColor color,
                        int style, int hatch, int opacity) {
    if (!img) return;
    img->fond_color  = color;
    img->fond_style  = style;
    img->fond_hatch  = hatch;
    if (opacity < 0)   opacity = 0;
    if (opacity > 255) opacity = 255;
    img->fond_opacity = opacity;
}

OwlImageColor owl_image_fond_color(const OwlImage* img) {
    return img ? img->fond_color : 0xFFFFFFFFu;
}
int owl_image_fond_style(const OwlImage* img)   { return img ? img->fond_style   : 0; }
int owl_image_fond_opacity(const OwlImage* img) { return img ? img->fond_opacity : 255; }

/* État global "image courante" (cible des fonctions d* sans <Image>
 * explicite). Posé par dDébutDessin, libéré par dFinDessin. NULL si
 * aucune session de dessin en cours.
 *
 * Note : non thread-safe (pas grave en V1, OWL est mono-thread).
 * À revisiter si on attaque le multithread (cf ROADMAP). */
static OwlImage* g_current_image = NULL;

OwlImage* owl_image_current(void)              { return g_current_image; }
void      owl_image_set_current(OwlImage* img) { g_current_image = img; }

void owl_image_clear(OwlImage* img, OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    fill_pixels(img->pixels, img->width * img->height, color);
}

/* ================================================================
 * DRAWING PRIMITIVES (Lot I.3b)
 *
 * Toutes les primitives clip silencieusement et utilisent un alpha-
 * blending source-over standard. Si l'alpha source vaut 255, on
 * remplace le pixel ; sinon on mixe avec celui présent.
 * ================================================================ */

/* Pose un pixel avec alpha-blending source-over. Si l'image est
 * invalide ou (x, y) hors bornes, no-op silencieux. */
static inline void plot_blend(OwlImage* img, int x, int y, OwlImageColor src) {
    if (!img->pixels) return;
    if (x < 0 || y < 0 || x >= img->width || y >= img->height) return;
    uint8_t* p = img->pixels + ((size_t)y * img->width + x) * 4;
    uint8_t srgba[4];
    color_to_rgba8(src, srgba);
    int sa = srgba[3];
    if (sa == 0) return;       /* totalement transparent : rien à faire */
    if (sa == 255) {
        p[0] = srgba[0]; p[1] = srgba[1]; p[2] = srgba[2]; p[3] = 255;
        return;
    }
    /*  : source-over canonique pour les composantes RGB, mais
     * l'alpha SORTIE prend la valeur de l'opacite source (canon
     * dStylo opacite N : le pixel rendu porte cette opacite, et n'est
     * pas sature a 255 par le canvas opaque sous-jacent). */
    p[0] = (uint8_t)((srgba[0] * sa + p[0] * (255 - sa) + 127) / 255);
    p[1] = (uint8_t)((srgba[1] * sa + p[1] * (255 - sa) + 127) / 255);
    p[2] = (uint8_t)((srgba[2] * sa + p[2] * (255 - sa) + 127) / 255);
    p[3] = (uint8_t)sa;
}

/*  : API publique vers plot_blend, utilisee par fn_dPoint pour
 * le cas opacite < 255 (alpha-blend RGB, alpha sortie = alpha source). */
void owl_image_blend_pixel(OwlImage* img, int x, int y, OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    plot_blend(img, x, y, color);
}

/* Pose un point épais (width × width pixels centré sur x, y). */
static void plot_thick(OwlImage* img, int cx, int cy,
                       OwlImageColor color, int width) {
    if (width <= 1) {
        plot_blend(img, cx, cy, color);
        return;
    }
    int half = width / 2;
    for (int dy = -half; dy < width - half; dy++) {
        for (int dx = -half; dx < width - half; dx++) {
            plot_blend(img, cx + dx, cy + dy, color);
        }
    }
}

/*  — échelle effective (EchelleDessin utilisateur × ratio device,
 * déjà composés dans img->drawScale) appliquée aux coordonnées et longueurs
 * logiques pour peindre à la résolution device du backing. No-op STRICT à 1.0
 * (Images classiques, ratio device 1 en headless) : les valeurs passent
 * inchangées, aucune régression sur le dessin existant.
 *
 * scale_coord  : position/coordonnée (peut être négative, pas de plancher).
 * scale_len    : taille/épaisseur (rayon, largeur de trait) — plancher à 1
 *                px pour qu'une épaisseur scalée reste visible. */
static inline int scale_coord(const OwlImage* img, int v) {
    double s = img->drawScale;
    if (s == 1.0) return v;
    return (int)lround((double)v * s);
}
static inline int scale_len(const OwlImage* img, int v) {
    double s = img->drawScale;
    if (s == 1.0) return v;
    int r = (int)lround((double)v * s);
    return r < 1 ? 1 : r;
}

/* Cœur device (coordonnées DÉJÀ scalées) — utilisé par les primitives
 * composites (contours, polylignes, soulignage texte) pour éviter le
 * double-scaling : elles scalent leurs propres arguments puis délèguent ici. */
static void draw_line_dev(OwlImage* img, int x1, int y1, int x2, int y2,
                          OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    if (width < 1) width = 1;
    /* Bresenham standard. */
    int dx = (x2 > x1) ? (x2 - x1) : (x1 - x2);
    int dy = (y2 > y1) ? (y2 - y1) : (y1 - y2);
    int sx = (x1 < x2) ? 1 : -1;
    int sy = (y1 < y2) ? 1 : -1;
    int err = dx - dy;
    int x = x1, y = y1;
    for (;;) {
        plot_thick(img, x, y, color, width);
        if (x == x2 && y == y2) break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x += sx; }
        if (e2 <  dx) { err += dx; y += sy; }
    }
}

void owl_image_draw_line(OwlImage* img, int x1, int y1, int x2, int y2,
                         OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    draw_line_dev(img, scale_coord(img, x1), scale_coord(img, y1),
                  scale_coord(img, x2), scale_coord(img, y2),
                  color, scale_len(img, width));
}

/* Cœur device du rectangle plein (coords déjà scalées) — délégué par le
 * dégradé pour son cas limite (épaisseur nulle). */
static void fill_rect_dev(OwlImage* img, int x1, int y1, int x2, int y2,
                          OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    /* Normaliser : (x1,y1) = top-left, (x2,y2) = bottom-right inclus. */
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
    /* Clamp aux bornes de l'image. */
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 >= img->width)  x2 = img->width  - 1;
    if (y2 >= img->height) y2 = img->height - 1;
    if (x1 > x2 || y1 > y2) return;

    /* Fast-path : couleur + opacité constantes sur tout le rectangle.
     * plot_blend par pixel re-décodait la couleur (color_to_rgba8),
     * re-testait les bornes et re-branchait sur l'alpha à CHAQUE pixel.
     * Ici on décode + on branche UNE fois, puis on parcourt le buffer
     * en pointeur direct (rectangle déjà clippé aux bornes). */
    uint8_t srgba[4];
    color_to_rgba8(color, srgba);
    int sa = srgba[3];
    if (sa == 0) return;                 /* totalement transparent : no-op */

    int      rowStride = img->width * 4;
    uint8_t* row       = img->pixels + ((size_t)y1 * img->width + x1) * 4;

    if (sa == 255) {
        /* Overwrite opaque : aucun mix, on pose la couleur telle quelle. */
        for (int y = y1; y <= y2; y++) {
            uint8_t* p = row;
            for (int x = x1; x <= x2; x++) {
                p[0] = srgba[0]; p[1] = srgba[1]; p[2] = srgba[2]; p[3] = 255;
                p += 4;
            }
            row += rowStride;
        }
        return;
    }

    /* Blend source-over inliné, BIT-EXACT avec plot_blend :
     *   out = (src*sa + dst*(255-sa) + 127) / 255   (par canal).
     * Le terme source (src*sa + 127) est constant sur le rectangle, donc
     * hoisté hors boucle par canal. La division par 255 est laissée telle
     * quelle : le compilateur la convertit en multiply-shift (diviseur
     * constant), et c'est exactement la même expression entière que
     * plot_blend — donc identique au pixel près. L'alpha SORTIE = alpha
     * source (cf. plot_blend ). */
    int     inv  = 255 - sa;
    int     sc0  = srgba[0] * sa + 127;
    int     sc1  = srgba[1] * sa + 127;
    int     sc2  = srgba[2] * sa + 127;
    uint8_t outA = (uint8_t)sa;
    for (int y = y1; y <= y2; y++) {
        uint8_t* p = row;
        for (int x = x1; x <= x2; x++) {
            p[0] = (uint8_t)((sc0 + p[0] * inv) / 255);
            p[1] = (uint8_t)((sc1 + p[1] * inv) / 255);
            p[2] = (uint8_t)((sc2 + p[2] * inv) / 255);
            p[3] = outA;
            p += 4;
        }
        row += rowStride;
    }
}

void owl_image_fill_rect(OwlImage* img, int x1, int y1, int x2, int y2,
                         OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    fill_rect_dev(img, scale_coord(img, x1), scale_coord(img, y1),
                  scale_coord(img, x2), scale_coord(img, y2), color);
}

void owl_image_draw_rect_outline(OwlImage* img, int x1, int y1,
                                 int x2, int y2,
                                 OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    /* Scaler coords + épaisseur puis déléguer aux segments device. */
    x1 = scale_coord(img, x1); y1 = scale_coord(img, y1);
    x2 = scale_coord(img, x2); y2 = scale_coord(img, y2);
    width = scale_len(img, width);
    /* Normaliser. */
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
    /* 4 segments. Pour width=1, c'est juste 4 lignes ; pour width>1,
     * plot_thick élargit chaque pixel. */
    draw_line_dev(img, x1, y1, x2, y1, color, width);   /* top */
    draw_line_dev(img, x1, y2, x2, y2, color, width);   /* bottom */
    draw_line_dev(img, x1, y1, x1, y2, color, width);   /* left */
    draw_line_dev(img, x2, y1, x2, y2, color, width);   /* right */
}

/* ================================================================
 * PRIMITIVES ANTICRÉNELÉES À COORDONNÉES FRACTIONNAIRES
 *
 * Convention du raster : le centre du pixel (c, r) est à la coordonnée
 * device entière (c, r) — cohérent avec le chemin entier (une ligne
 * verticale à x=10 remplit la colonne 10). Le sous-pixel vient des
 * coordonnées fractionnaires : une verticale à x=10.5 répartit sa
 * couverture sur les colonnes 10 et 11.
 * ================================================================ */

/* Pose un pixel avec une couverture fractionnaire cov∈[0,1] : l'alpha
 * source est modulé par cov puis alpha-blendé. cov<=0 = no-op. */
static inline void plot_cov(OwlImage* img, int x, int y,
                            OwlImageColor color, double cov) {
    if (cov <= 0.0) return;
    if (cov > 1.0) cov = 1.0;
    int srcA = (int)((color >> 24) & 0xFFu);
    if (srcA == 0) srcA = 255;   /* couleur sans alpha explicite -> opaque */
    int a = (int)((double)srcA * cov + 0.5);
    if (a <= 0) return;
    if (a > 255) a = 255;
    OwlImageColor c = (color & 0x00FFFFFFu) | ((OwlImageColor)a << 24);
    plot_blend(img, x, y, c);
}

/* Cœur device (coords DÉJÀ scalées) de la ligne anticrénelée. Modèle de
 * couverture par distance au segment (capsule SDF) : couverture d'un pixel
 * = clamp(demiLargeur + 0.5 - distance, 0, 1). */
static void draw_line_aa_dev(OwlImage* img, double x1, double y1,
                             double x2, double y2,
                             OwlImageColor color, double w) {
    if (!owl_image_valid(img)) return;
    if (w < 1.0) w = 1.0;
    double half = w * 0.5;
    double pad  = half + 1.0;
    double minx = (x1 < x2 ? x1 : x2) - pad;
    double maxx = (x1 > x2 ? x1 : x2) + pad;
    double miny = (y1 < y2 ? y1 : y2) - pad;
    double maxy = (y1 > y2 ? y1 : y2) + pad;
    int ix0 = (int)floor(minx), ix1 = (int)ceil(maxx);
    int iy0 = (int)floor(miny), iy1 = (int)ceil(maxy);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > img->width  - 1) ix1 = img->width  - 1;
    if (iy1 > img->height - 1) iy1 = img->height - 1;
    double dx = x2 - x1, dy = y2 - y1;
    double len2 = dx * dx + dy * dy;
    for (int py = iy0; py <= iy1; py++) {
        for (int px = ix0; px <= ix1; px++) {
            double t = 0.0;
            if (len2 > 1e-9) {
                t = ((px - x1) * dx + (py - y1) * dy) / len2;
                if (t < 0.0) t = 0.0; else if (t > 1.0) t = 1.0;
            }
            double cxp = x1 + t * dx, cyp = y1 + t * dy;
            double ddx = px - cxp, ddy = py - cyp;
            double dist = sqrt(ddx * ddx + ddy * ddy);
            plot_cov(img, px, py, color, half + 0.5 - dist);
        }
    }
}

void owl_image_draw_line_aa(OwlImage* img, double x1, double y1,
                            double x2, double y2,
                            OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    double w = (double)width * s;
    if (w < 1.0) w = 1.0;
    draw_line_aa_dev(img, x1 * s, y1 * s, x2 * s, y2 * s, color, w);
}

void owl_image_fill_rect_aa(OwlImage* img, double x1, double y1,
                            double x2, double y2, OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    x1 *= s; y1 *= s; x2 *= s; y2 *= s;
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    /* Centre du pixel à la coordonnée entière : la cellule du pixel c
     * couvre [c-0.5, c+0.5]. La zone pleine s'étend donc de x1-0.5 à
     * x2+0.5 (dégénère en remplissage inclusif x1..x2 à coords entières). */
    double rx0 = x1 - 0.5, rx1 = x2 + 0.5;
    double ry0 = y1 - 0.5, ry1 = y2 + 0.5;
    int ix0 = (int)floor(rx0), ix1 = (int)ceil(rx1);
    int iy0 = (int)floor(ry0), iy1 = (int)ceil(ry1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > img->width  - 1) ix1 = img->width  - 1;
    if (iy1 > img->height - 1) iy1 = img->height - 1;
    /* L'AA d'un rect plein ne concerne que les 4 bords fractionnaires :
     * à l'intérieur, le recouvrement horizontal du pixel vaut 1 (ovx == 1).
     * On encadre l'intervalle de colonnes pleines [L, R] depuis les deux
     * bords et on y pose directement cov = ovy, sans recalculer ovx. */
    for (int py = iy0; py <= iy1; py++) {
        double cyl = py - 0.5, cyr = py + 0.5;
        double ovy = (cyr < ry1 ? cyr : ry1) - (cyl > ry0 ? cyl : ry0);
        if (ovy <= 0.0) continue;
        if (ovy > 1.0) ovy = 1.0;
        int px = ix0;
        for (; px <= ix1; px++) {
            double cxl = px - 0.5, cxr = px + 0.5;
            double ovx = (cxr < rx1 ? cxr : rx1) - (cxl > rx0 ? cxl : rx0);
            if (ovx >= 1.0) break;
            if (ovx > 0.0) plot_cov(img, px, py, color, ovx * ovy);
        }
        int L = px;
        int R = ix1;
        for (; R >= L; R--) {
            double cxl = R - 0.5, cxr = R + 0.5;
            double ovx = (cxr < rx1 ? cxr : rx1) - (cxl > rx0 ? cxl : rx0);
            if (ovx >= 1.0) break;
            if (ovx > 0.0) plot_cov(img, R, py, color, ovx * ovy);
        }
        for (px = L; px <= R; px++) plot_cov(img, px, py, color, ovy);
    }
}

void owl_image_draw_rect_outline_aa(OwlImage* img, double x1, double y1,
                                    double x2, double y2,
                                    OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    x1 *= s; y1 *= s; x2 *= s; y2 *= s;
    double w = (double)width * s;
    if (w < 1.0) w = 1.0;
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    draw_line_aa_dev(img, x1, y1, x2, y1, color, w);   /* top */
    draw_line_aa_dev(img, x1, y2, x2, y2, color, w);   /* bottom */
    draw_line_aa_dev(img, x1, y1, x1, y2, color, w);   /* left */
    draw_line_aa_dev(img, x2, y1, x2, y2, color, w);   /* right */
}

/* ================================================================
 * ELLIPSES, ARCS, CORDES, PORTIONS (Lot I.3c)
 *
 * Implémentation : test point-in-shape par scan de la bbox. Simple,
 * correct, pas le plus rapide mais OK pour V1 sur les tailles
 * courantes. Pour les gros cercles (>500px de rayon) on aura intérêt
 * à passer en midpoint ellipse + scan-line en V2.
 *
 * Repère écran : y croît vers le bas. Pour les angles canon
 * (sens trigonométrique standard, 0 = est, 90 = nord, etc.), on
 * inverse le signe de dy au calcul des angles.
 * ================================================================ */

/* Calcul l'angle (en radians, plage [-π, π]) d'un point par rapport
 * au centre de l'ellipse. Tient compte de l'inversion d'axe Y et
 * normalise via les rayons pour fonctionner aussi sur ellipses. */
static double angle_at_point(int cx, int cy, int rx, int ry,
                             int px, int py) {
    if (rx == 0) rx = 1;
    if (ry == 0) ry = 1;
    /* Normaliser dans l'espace cercle unitaire pour que l'angle
     * paramétrique soit cohérent sur les ellipses. */
    double dx = (double)(px - cx) / (double)rx;
    double dy = (double)(cy - py) / (double)ry;  /* y inversé */
    return atan2(dy, dx);
}

/* Renvoie true si le point (px, py) est dans la zone de l'arc défini
 * par les angles (start, end) en sens trigonométrique. Gère le wrap. */
static bool angle_in_arc(double a, double start, double end) {
    /* Normalise a, start, end à [0, 2π). */
    const double TAU = 2.0 * 3.14159265358979323846;
    a     = fmod(a     + TAU, TAU);
    start = fmod(start + TAU, TAU);
    end   = fmod(end   + TAU, TAU);
    if (start <= end) return (a >= start && a <= end);
    /* Wrap : ex. start = 350°, end = 10° → arc traverse 0. */
    return (a >= start || a <= end);
}

/* Test point dans ellipse alignée. */
static bool point_in_ellipse(int cx, int cy, int rx, int ry, int px, int py) {
    if (rx <= 0 || ry <= 0) return false;
    double nx = (double)(px - cx) / (double)rx;
    double ny = (double)(py - cy) / (double)ry;
    return (nx * nx + ny * ny) <= 1.0;
}

void owl_image_fill_ellipse(OwlImage* img, int x1, int y1, int x2, int y2,
                            OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    x1 = scale_coord(img, x1); y1 = scale_coord(img, y1);
    x2 = scale_coord(img, x2); y2 = scale_coord(img, y2);
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
    int cx2 = x1 + x2;  /* 2*cx, on évite la div par 2 pour précision */
    int cy2 = y1 + y2;
    int rx = (x2 - x1) / 2;
    int ry = (y2 - y1) / 2;
    if (rx <= 0 || ry <= 0) return;
    /* Centre = (cx2/2, cy2/2). Pour la précision on travaille en
     * coordonnées doubles. */
    double cx = cx2 / 2.0;
    double cy = cy2 / 2.0;
    /* Clamp aux bornes de l'image. */
    int sx = x1 < 0 ? 0 : x1;
    int sy = y1 < 0 ? 0 : y1;
    int ex = x2 >= img->width  ? img->width  - 1 : x2;
    int ey = y2 >= img->height ? img->height - 1 : y2;
    for (int py = sy; py <= ey; py++) {
        for (int px = sx; px <= ex; px++) {
            double nx = (px - cx) / (double)rx;
            double ny = (py - cy) / (double)ry;
            if (nx * nx + ny * ny <= 1.0) {
                plot_blend(img, px, py, color);
            }
        }
    }
}

void owl_image_draw_ellipse_outline(OwlImage* img, int x1, int y1, int x2, int y2,
                                    OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    x1 = scale_coord(img, x1); y1 = scale_coord(img, y1);
    x2 = scale_coord(img, x2); y2 = scale_coord(img, y2);
    width = scale_len(img, width);
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
    int rx = (x2 - x1) / 2;
    int ry = (y2 - y1) / 2;
    if (rx <= 0 || ry <= 0) return;
    /* Échantillonnage paramétrique : N points = max(rx, ry) * 4
     * (assez pour avoir < 1 pixel entre échantillons). */
    int rmax = rx > ry ? rx : ry;
    int n = rmax * 4;
    if (n < 16) n = 16;
    double cx = (x1 + x2) / 2.0;
    double cy = (y1 + y2) / 2.0;
    if (width < 1) width = 1;
    for (int i = 0; i < n; i++) {
        double t = (i * 2.0 * 3.14159265358979323846) / n;
        int px = (int)(cx + rx * cos(t) + 0.5);
        int py = (int)(cy + ry * sin(t) + 0.5);
        plot_thick(img, px, py, color, width);
    }
}

/* Cœur device de l'arc (coords déjà scalées) — délégué par les contours
 * composites (corde, portion) après scaling de leurs propres arguments. */
static void draw_arc_dev(OwlImage* img, int x1, int y1, int x2, int y2,
                         int xs, int ys, int xe, int ye,
                         OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
    int rx = (x2 - x1) / 2;
    int ry = (y2 - y1) / 2;
    if (rx <= 0 || ry <= 0) return;
    int cx_i = (x1 + x2) / 2;
    int cy_i = (y1 + y2) / 2;
    double cx = (x1 + x2) / 2.0;
    double cy = (y1 + y2) / 2.0;
    /* Angles paramétriques start/end (sens trigonométrique). */
    double a_start = angle_at_point(cx_i, cy_i, rx, ry, xs, ys);
    double a_end   = angle_at_point(cx_i, cy_i, rx, ry, xe, ye);
    /* Échantillonnage. Sens trigonométrique = anti-horaire dans le
     * repère mathématique = horaire à l'écran (y inversé). On va de
     * a_start vers a_end en augmentant l'angle. */
    const double TAU = 2.0 * 3.14159265358979323846;
    double span = a_end - a_start;
    while (span <  0)   span += TAU;
    while (span > TAU)  span -= TAU;
    int rmax = rx > ry ? rx : ry;
    int n = (int)(rmax * span * 4.0 / TAU);
    if (n < 8) n = 8;
    if (width < 1) width = 1;
    for (int i = 0; i <= n; i++) {
        double t = a_start + span * i / n;
        /* Repère écran : sin inversé pour faire face en bas du repère
         * mathématique. cos garde son signe. */
        int px = (int)(cx + rx * cos(t) + 0.5);
        int py = (int)(cy - ry * sin(t) + 0.5);
        plot_thick(img, px, py, color, width);
    }
}

void owl_image_draw_arc(OwlImage* img, int x1, int y1, int x2, int y2,
                        int xs, int ys, int xe, int ye,
                        OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    draw_arc_dev(img, scale_coord(img, x1), scale_coord(img, y1),
                 scale_coord(img, x2), scale_coord(img, y2),
                 scale_coord(img, xs), scale_coord(img, ys),
                 scale_coord(img, xe), scale_coord(img, ye),
                 color, scale_len(img, width));
}

void owl_image_fill_chord(OwlImage* img, int x1, int y1, int x2, int y2,
                          int xs, int ys, int xe, int ye,
                          OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    x1 = scale_coord(img, x1); y1 = scale_coord(img, y1);
    x2 = scale_coord(img, x2); y2 = scale_coord(img, y2);
    xs = scale_coord(img, xs); ys = scale_coord(img, ys);
    xe = scale_coord(img, xe); ye = scale_coord(img, ye);
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
    int rx = (x2 - x1) / 2;
    int ry = (y2 - y1) / 2;
    if (rx <= 0 || ry <= 0) return;
    int cx_i = (x1 + x2) / 2;
    int cy_i = (y1 + y2) / 2;
    /* Côté de la corde où se trouve l'arc : on regarde le signe du
     * produit en croix d'un point sur l'arc à mi-chemin entre xs/ys
     * et xe/ye (ce milieu d'arc est forcément du bon côté). */
    double a_start = angle_at_point(cx_i, cy_i, rx, ry, xs, ys);
    double a_end   = angle_at_point(cx_i, cy_i, rx, ry, xe, ye);
    const double TAU = 2.0 * 3.14159265358979323846;
    double span = a_end - a_start;
    while (span <  0)   span += TAU;
    while (span > TAU)  span -= TAU;
    double a_mid = a_start + span / 2.0;
    double mx = cx_i + rx * cos(a_mid);
    double my = cy_i - ry * sin(a_mid);

    /* Direction de la corde et signe attendu côté arc. */
    int dx_chord = xe - xs;
    int dy_chord = ye - ys;
    /* Cross product (mid - xs) x (chord). > 0 ou < 0 selon le côté. */
    double sign_arc = (mx - xs) * dy_chord - (my - ys) * dx_chord;

    /* Clamp aux bornes. */
    int sx = x1 < 0 ? 0 : x1;
    int sy = y1 < 0 ? 0 : y1;
    int ex = x2 >= img->width  ? img->width  - 1 : x2;
    int ey = y2 >= img->height ? img->height - 1 : y2;
    for (int py = sy; py <= ey; py++) {
        for (int px = sx; px <= ex; px++) {
            if (!point_in_ellipse(cx_i, cy_i, rx, ry, px, py)) continue;
            double s = (double)(px - xs) * dy_chord - (double)(py - ys) * dx_chord;
            /* Même signe que mid → côté arc. Le 0 (sur la corde) est
             * inclus pour ne pas laisser de trou visuel. */
            bool same_side = (sign_arc >= 0 && s >= 0) ||
                             (sign_arc <  0 && s <= 0);
            if (same_side) {
                plot_blend(img, px, py, color);
            }
        }
    }
}

void owl_image_draw_chord_outline(OwlImage* img, int x1, int y1, int x2, int y2,
                                  int xs, int ys, int xe, int ye,
                                  OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    /* Scaler puis déléguer aux cœurs device (évite le double-scaling). */
    x1 = scale_coord(img, x1); y1 = scale_coord(img, y1);
    x2 = scale_coord(img, x2); y2 = scale_coord(img, y2);
    xs = scale_coord(img, xs); ys = scale_coord(img, ys);
    xe = scale_coord(img, xe); ye = scale_coord(img, ye);
    width = scale_len(img, width);
    /* Arc + corde droite. */
    draw_arc_dev(img, x1, y1, x2, y2, xs, ys, xe, ye, color, width);
    draw_line_dev(img, xs, ys, xe, ye, color, width);
}

void owl_image_fill_pie(OwlImage* img, int x1, int y1, int x2, int y2,
                        int xs, int ys, int xe, int ye,
                        OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    x1 = scale_coord(img, x1); y1 = scale_coord(img, y1);
    x2 = scale_coord(img, x2); y2 = scale_coord(img, y2);
    xs = scale_coord(img, xs); ys = scale_coord(img, ys);
    xe = scale_coord(img, xe); ye = scale_coord(img, ye);
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
    int rx = (x2 - x1) / 2;
    int ry = (y2 - y1) / 2;
    if (rx <= 0 || ry <= 0) return;
    int cx = (x1 + x2) / 2;
    int cy = (y1 + y2) / 2;
    double a_start = angle_at_point(cx, cy, rx, ry, xs, ys);
    double a_end   = angle_at_point(cx, cy, rx, ry, xe, ye);

    int sx = x1 < 0 ? 0 : x1;
    int sy = y1 < 0 ? 0 : y1;
    int ex = x2 >= img->width  ? img->width  - 1 : x2;
    int ey = y2 >= img->height ? img->height - 1 : y2;
    for (int py = sy; py <= ey; py++) {
        for (int px = sx; px <= ex; px++) {
            if (!point_in_ellipse(cx, cy, rx, ry, px, py)) continue;
            double a = angle_at_point(cx, cy, rx, ry, px, py);
            if (angle_in_arc(a, a_start, a_end)) {
                plot_blend(img, px, py, color);
            }
        }
    }
}

void owl_image_draw_pie_outline(OwlImage* img, int x1, int y1, int x2, int y2,
                                int xs, int ys, int xe, int ye,
                                OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    x1 = scale_coord(img, x1); y1 = scale_coord(img, y1);
    x2 = scale_coord(img, x2); y2 = scale_coord(img, y2);
    xs = scale_coord(img, xs); ys = scale_coord(img, ys);
    xe = scale_coord(img, xe); ye = scale_coord(img, ye);
    width = scale_len(img, width);
    int cx = (x1 + x2) / 2;
    int cy = (y1 + y2) / 2;
    /* Arc + 2 rayons centre→point (cœurs device, coords déjà scalées). */
    draw_arc_dev(img, x1, y1, x2, y2, xs, ys, xe, ye, color, width);
    draw_line_dev(img, cx, cy, xs, ys, color, width);
    draw_line_dev(img, cx, cy, xe, ye, color, width);
}

/* ================================================================
 * FORMES COURBES ANTICRÉNELÉES À COORDONNÉES FRACTIONNAIRES
 *
 * Même convention de raster que  : le centre du pixel (c, r) est
 * à la coordonnée device entière (c, r). Le remplissage d'une forme pleine
 * dérive la couverture d'un pixel de bord du champ de distance signé à sa
 * frontière : cov = clamp(0.5 + d / (2*AA_HALF), 0, 1), d positif à
 * l'intérieur. AA_HALF > 0.5 est nécessaire pour qu'un bord/apex tombant
 * pile entre deux centres de pixels (± 0.5) répartisse une couverture
 * partielle de part et d'autre, au lieu de saturer d'un côté.
 * ================================================================ */

#ifndef OWL_PI
#define OWL_PI 3.14159265358979323846
#endif

/* Demi-largeur du biseau sous-pixel (en pixels device). */
#define AA_HALF 0.75

/* Couverture [0,1] d'un pixel pour une ellipse pleine centrée (cx, cy) de
 * rayons (rx, ry). Champ de distance signé approché au premier ordre :
 * d ≈ -f / |∇f| avec f = (nx² + ny²) - 1 (négatif à l'intérieur). */
static double ellipse_fill_cov(double cx, double cy, double rx, double ry,
                               int px, int py) {
    double dx = (double)px - cx;
    double dy = (double)py - cy;
    double nx = dx / rx, ny = dy / ry;
    double f  = nx * nx + ny * ny - 1.0;     /* < 0 dedans */
    double gx = 2.0 * dx / (rx * rx);
    double gy = 2.0 * dy / (ry * ry);
    double gl = sqrt(gx * gx + gy * gy);
    double d  = (gl > 1e-9) ? (-f / gl) : (f < 0.0 ? 1e9 : -1e9);
    return 0.5 + d / (2.0 * AA_HALF);
}

/* Angle paramétrique (repère écran, y inversé) d'un point par rapport au
 * centre normalisé par les rayons — variante double de angle_at_point. */
static double angle_at_pointd(double cx, double cy, double rx, double ry,
                              double px, double py) {
    if (rx == 0.0) rx = 1.0;
    if (ry == 0.0) ry = 1.0;
    double dx = (px - cx) / rx;
    double dy = (cy - py) / ry;             /* y inversé */
    return atan2(dy, dx);
}

void owl_image_fill_ellipse_aa(OwlImage* img, double x1, double y1,
                               double x2, double y2, OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    x1 *= s; y1 *= s; x2 *= s; y2 *= s;
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    double cx = (x1 + x2) * 0.5, cy = (y1 + y2) * 0.5;
    double rx = (x2 - x1) * 0.5, ry = (y2 - y1) * 0.5;
    if (rx <= 0.0 || ry <= 0.0) return;
    int ix0 = (int)floor(x1 - 1.0), ix1 = (int)ceil(x2 + 1.0);
    int iy0 = (int)floor(y1 - 1.0), iy1 = (int)ceil(y2 + 1.0);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > img->width  - 1) ix1 = img->width  - 1;
    if (iy1 > img->height - 1) iy1 = img->height - 1;
    /* Fast-path intérieur : la couverture d'un pixel n'est partielle que dans
     * l'anneau de bord (0 < cov < 1). Dès que cov >= 1 (pixel entièrement
     * dedans), plot_cov sature de toute façon à 1 — autant y poser 1.0 en
     * direct sans payer le champ de distance (sqrt) d'ellipse_fill_cov. Sur
     * une scanline, la couverture est unimodale : {cov >= 1} est un intervalle
     * [L, R] contigu, encadré en partant des deux bords. */
    for (int py = iy0; py <= iy1; py++) {
        int px = ix0;
        for (; px <= ix1; px++) {
            double cov = ellipse_fill_cov(cx, cy, rx, ry, px, py);
            if (cov >= 1.0) break;
            plot_cov(img, px, py, color, cov);
        }
        int L = px;
        int R = ix1;
        for (; R >= L; R--) {
            double cov = ellipse_fill_cov(cx, cy, rx, ry, R, py);
            if (cov >= 1.0) break;
            plot_cov(img, R, py, color, cov);
        }
        for (px = L; px <= R; px++) plot_cov(img, px, py, color, 1.0);
    }
}

/* Cœur device (coords déjà scalées) de l'arc anticrénelé : échantillonne
 * la courbe et relie les points par des segments dLigne AA. */
static void draw_arc_aa_dev(OwlImage* img, double x1, double y1,
                            double x2, double y2,
                            double xs, double ys, double xe, double ye,
                            OwlImageColor color, double w) {
    if (!owl_image_valid(img)) return;
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    double cx = (x1 + x2) * 0.5, cy = (y1 + y2) * 0.5;
    double rx = (x2 - x1) * 0.5, ry = (y2 - y1) * 0.5;
    if (rx <= 0.0 || ry <= 0.0) return;
    double a_start = angle_at_pointd(cx, cy, rx, ry, xs, ys);
    double a_end   = angle_at_pointd(cx, cy, rx, ry, xe, ye);
    const double TAU = 2.0 * OWL_PI;
    double span = a_end - a_start;
    while (span <  0.0)  span += TAU;
    while (span > TAU)   span -= TAU;
    double rmax = rx > ry ? rx : ry;
    int n = (int)(rmax * span * 4.0 / TAU);
    if (n < 8) n = 8;
    double pxprev = cx + rx * cos(a_start);
    double pyprev = cy - ry * sin(a_start);
    for (int i = 1; i <= n; i++) {
        double t  = a_start + span * i / n;
        double px = cx + rx * cos(t);
        double py = cy - ry * sin(t);
        draw_line_aa_dev(img, pxprev, pyprev, px, py, color, w);
        pxprev = px; pyprev = py;
    }
}

void owl_image_draw_arc_aa(OwlImage* img, double x1, double y1,
                           double x2, double y2,
                           double xs, double ys, double xe, double ye,
                           OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    double w = (double)width * s;
    if (w < 1.0) w = 1.0;
    draw_arc_aa_dev(img, x1 * s, y1 * s, x2 * s, y2 * s,
                    xs * s, ys * s, xe * s, ye * s, color, w);
}

void owl_image_draw_ellipse_outline_aa(OwlImage* img, double x1, double y1,
                                       double x2, double y2,
                                       OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    double w = (double)width * s;
    if (w < 1.0) w = 1.0;
    x1 *= s; y1 *= s; x2 *= s; y2 *= s;
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    double cx = (x1 + x2) * 0.5, cy = (y1 + y2) * 0.5;
    double rx = (x2 - x1) * 0.5, ry = (y2 - y1) * 0.5;
    if (rx <= 0.0 || ry <= 0.0) return;
    double rmax = rx > ry ? rx : ry;
    int n = (int)(rmax * 4.0);
    if (n < 16) n = 16;
    const double TAU = 2.0 * OWL_PI;
    double pxprev = cx + rx, pyprev = cy;    /* t = 0 */
    for (int i = 1; i <= n; i++) {
        double t  = TAU * i / n;
        double px = cx + rx * cos(t);
        double py = cy + ry * sin(t);
        draw_line_aa_dev(img, pxprev, pyprev, px, py, color, w);
        pxprev = px; pyprev = py;
    }
}

/* Finalise un pixel d'une zone corde/portion à partir de la couverture
 * d'ellipse déjà connue (`ecov`). Isolée du scan de bbox pour que le
 * fast-path intérieur puisse l'appeler avec ecov = 1.0 (couverture pleine)
 * sans recalculer le champ de distance d'ellipse. Reproduit à l'identique
 * l'ancien corps : clamp final par plot_cov, corde = min(ecov, demi-plan),
 * portion = test binaire de secteur. */
static inline void region_plot_pixel(OwlImage* img, int px, int py,
                                     double ecov, int mode,
                                     double cx, double cy, double rx, double ry,
                                     double xs, double ys,
                                     double dx_chord, double dy_chord,
                                     double chord_len, double sign_arc,
                                     double a_start, double a_end,
                                     OwlImageColor color) {
    if (ecov <= 0.0) return;
    double cov = ecov;
    if (mode == 0) {
        /* Corde : couverture anticrénelée du demi-plan côté arc. */
        if (chord_len > 1e-9) {
            double sdt = ((double)px - xs) * dy_chord
                       - ((double)py - ys) * dx_chord;
            /* distance signée orientée (positive côté arc). */
            double d = (sign_arc >= 0.0 ? sdt : -sdt) / chord_len;
            double hc = 0.5 + d / (2.0 * AA_HALF);
            if (hc < cov) cov = hc;
        }
    } else {
        /* Portion : appartenance au secteur (test binaire au centre ;
         * les deux rayons droits restent nets, raffinement futur). */
        double a = angle_at_pointd(cx, cy, rx, ry, (double)px, (double)py);
        if (!angle_in_arc(a, a_start, a_end)) return;
    }
    plot_cov(img, px, py, color, cov);
}

/* Remplissage AA d'une zone bornée par l'ellipse et une droite (corde) ou
 * un secteur angulaire (portion). `mode` = 0 corde, 1 portion. */
static void fill_ellipse_region_aa(OwlImage* img, double x1, double y1,
                                   double x2, double y2,
                                   double xs, double ys, double xe, double ye,
                                   OwlImageColor color, int mode) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    x1 *= s; y1 *= s; x2 *= s; y2 *= s;
    xs *= s; ys *= s; xe *= s; ye *= s;
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }
    double cx = (x1 + x2) * 0.5, cy = (y1 + y2) * 0.5;
    double rx = (x2 - x1) * 0.5, ry = (y2 - y1) * 0.5;
    if (rx <= 0.0 || ry <= 0.0) return;

    /* Secteur angulaire (portion) : bornes d'angle paramétrique. */
    double a_start = angle_at_pointd(cx, cy, rx, ry, xs, ys);
    double a_end   = angle_at_pointd(cx, cy, rx, ry, xe, ye);

    /* Corde : direction + côté de l'arc (signe du produit en croix). */
    const double TAU = 2.0 * OWL_PI;
    double span = a_end - a_start;
    while (span <  0.0) span += TAU;
    while (span > TAU)  span -= TAU;
    double a_mid = a_start + span * 0.5;
    double mx = cx + rx * cos(a_mid);
    double my = cy - ry * sin(a_mid);
    double dx_chord = xe - xs, dy_chord = ye - ys;
    double chord_len = sqrt(dx_chord * dx_chord + dy_chord * dy_chord);
    double sign_arc = (mx - xs) * dy_chord - (my - ys) * dx_chord;

    int ix0 = (int)floor(x1 - 1.0), ix1 = (int)ceil(x2 + 1.0);
    int iy0 = (int)floor(y1 - 1.0), iy1 = (int)ceil(y2 + 1.0);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > img->width  - 1) ix1 = img->width  - 1;
    if (iy1 > img->height - 1) iy1 = img->height - 1;
    /* Même fast-path intérieur que l'ellipse pleine : on encadre l'intervalle
     * [L, R] où la couverture d'ellipse vaut 1 (via les deux bords), puis on
     * finalise l'intérieur avec ecov = 1.0 — sans sqrt. La réduction corde
     * (linéaire) et le test de secteur portion restent appliqués pixel par
     * pixel, donc le rendu est identique. */
    for (int py = iy0; py <= iy1; py++) {
        int px = ix0;
        for (; px <= ix1; px++) {
            double ecov = ellipse_fill_cov(cx, cy, rx, ry, px, py);
            if (ecov >= 1.0) break;
            region_plot_pixel(img, px, py, ecov, mode, cx, cy, rx, ry,
                              xs, ys, dx_chord, dy_chord, chord_len, sign_arc,
                              a_start, a_end, color);
        }
        int L = px;
        int R = ix1;
        for (; R >= L; R--) {
            double ecov = ellipse_fill_cov(cx, cy, rx, ry, R, py);
            if (ecov >= 1.0) break;
            region_plot_pixel(img, R, py, ecov, mode, cx, cy, rx, ry,
                              xs, ys, dx_chord, dy_chord, chord_len, sign_arc,
                              a_start, a_end, color);
        }
        for (px = L; px <= R; px++) {
            region_plot_pixel(img, px, py, 1.0, mode, cx, cy, rx, ry,
                              xs, ys, dx_chord, dy_chord, chord_len, sign_arc,
                              a_start, a_end, color);
        }
    }
}

void owl_image_fill_chord_aa(OwlImage* img, double x1, double y1,
                             double x2, double y2,
                             double xs, double ys, double xe, double ye,
                             OwlImageColor color) {
    fill_ellipse_region_aa(img, x1, y1, x2, y2, xs, ys, xe, ye, color, 0);
}

void owl_image_fill_pie_aa(OwlImage* img, double x1, double y1,
                           double x2, double y2,
                           double xs, double ys, double xe, double ye,
                           OwlImageColor color) {
    fill_ellipse_region_aa(img, x1, y1, x2, y2, xs, ys, xe, ye, color, 1);
}

void owl_image_draw_chord_outline_aa(OwlImage* img, double x1, double y1,
                                     double x2, double y2,
                                     double xs, double ys, double xe, double ye,
                                     OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    double w = (double)width * s;
    if (w < 1.0) w = 1.0;
    draw_arc_aa_dev(img, x1 * s, y1 * s, x2 * s, y2 * s,
                    xs * s, ys * s, xe * s, ye * s, color, w);
    draw_line_aa_dev(img, xs * s, ys * s, xe * s, ye * s, color, w);
}

void owl_image_draw_pie_outline_aa(OwlImage* img, double x1, double y1,
                                   double x2, double y2,
                                   double xs, double ys, double xe, double ye,
                                   OwlImageColor color, int width) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    double w = (double)width * s;
    if (w < 1.0) w = 1.0;
    double cx = (x1 + x2) * 0.5 * s;
    double cy = (y1 + y2) * 0.5 * s;
    draw_arc_aa_dev(img, x1 * s, y1 * s, x2 * s, y2 * s,
                    xs * s, ys * s, xe * s, ye * s, color, w);
    draw_line_aa_dev(img, cx, cy, xs * s, ys * s, color, w);
    draw_line_aa_dev(img, cx, cy, xe * s, ye * s, color, w);
}

/* ================================================================
 * POLYGONES, POLYLIGNES, FLOOD FILL (Lot I.3d)
 * ================================================================ */

void owl_image_fill_polygon(OwlImage* img, const int* coords, int count,
                            OwlImageColor color) {
    if (!owl_image_valid(img) || !coords || count < 3) return;

    /* Scaling device : copie scalée des sommets si échelle != 1.0 (sinon
     * on travaille directement sur le tableau d'origine, zéro alloc). */
    int* scaled = NULL;
    if (img->drawScale != 1.0) {
        scaled = (int*)malloc(sizeof(int) * 2 * count);
        if (!scaled) return;
        for (int i = 0; i < count; i++) {
            scaled[2 * i]     = scale_coord(img, coords[2 * i]);
            scaled[2 * i + 1] = scale_coord(img, coords[2 * i + 1]);
        }
        coords = scaled;
    }

    /* Bornes verticales du polygone, clampées à l'image. */
    int ymin = coords[1];
    int ymax = coords[1];
    for (int i = 1; i < count; i++) {
        int y = coords[2 * i + 1];
        if (y < ymin) ymin = y;
        if (y > ymax) ymax = y;
    }
    if (ymin < 0) ymin = 0;
    if (ymax >= img->height) ymax = img->height - 1;
    if (ymin > ymax) { free(scaled); return; }

    /* Pour chaque ligne y, on calcule les x d'intersection avec les
     * arêtes du polygone, on trie, et on remplit entre paires. La
     * limite max d'intersections par ligne est `count`. */
    int* xs = (int*)malloc(sizeof(int) * count);
    if (!xs) { free(scaled); return; }

    for (int y = ymin; y <= ymax; y++) {
        int n = 0;
        for (int i = 0; i < count; i++) {
            int j = (i + 1) % count;
            int xi = coords[2 * i];
            int yi = coords[2 * i + 1];
            int xj = coords[2 * j];
            int yj = coords[2 * j + 1];
            /* L'arête traverse-t-elle la ligne scanline y ? On utilise
             * la convention "min inclus, max exclus" pour éviter les
             * doubles comptages aux sommets. */
            if ((yi <= y && yj >  y) || (yj <= y && yi >  y)) {
                /* Intersection x = xi + (y - yi) * (xj - xi) / (yj - yi). */
                double xinter = xi + (double)(y - yi) * (xj - xi) / (double)(yj - yi);
                xs[n++] = (int)(xinter + 0.5);
            }
        }
        /* Tri par insertion (n petit en pratique). */
        for (int i = 1; i < n; i++) {
            int v = xs[i], k = i - 1;
            while (k >= 0 && xs[k] > v) { xs[k + 1] = xs[k]; k--; }
            xs[k + 1] = v;
        }
        /* Remplir entre paires. */
        for (int i = 0; i + 1 < n; i += 2) {
            int xa = xs[i], xb = xs[i + 1];
            if (xa < 0) xa = 0;
            if (xb >= img->width) xb = img->width - 1;
            for (int x = xa; x <= xb; x++) {
                plot_blend(img, x, y, color);
            }
        }
    }
    free(xs);
    free(scaled);
}

void owl_image_draw_polyline(OwlImage* img, const int* coords, int count,
                             OwlImageColor color, int width, bool closed) {
    if (!owl_image_valid(img) || !coords || count < 2) return;
    if (width < 1) width = 1;
    width = scale_len(img, width);
    /* Segments tracés via le cœur device : on scale chaque sommet à la volée. */
    for (int i = 0; i + 1 < count; i++) {
        draw_line_dev(img,
            scale_coord(img, coords[2 * i]),     scale_coord(img, coords[2 * i + 1]),
            scale_coord(img, coords[2 * i + 2]), scale_coord(img, coords[2 * i + 3]),
            color, width);
    }
    if (closed && count >= 3) {
        draw_line_dev(img,
            scale_coord(img, coords[2 * (count - 1)]), scale_coord(img, coords[2 * (count - 1) + 1]),
            scale_coord(img, coords[0]),               scale_coord(img, coords[1]),
            color, width);
    }
}

/* ================================================================
 * POLYGONES / POLYLIGNES / POINTS ANTICRÉNELÉS
 * ================================================================ */

/* Distance² du point (px, py) au segment [a, b]. */
static double seg_dist2(double px, double py, double ax, double ay,
                        double bx, double by) {
    double dx = bx - ax, dy = by - ay;
    double len2 = dx * dx + dy * dy;
    double t = 0.0;
    if (len2 > 1e-12) {
        t = ((px - ax) * dx + (py - ay) * dy) / len2;
        if (t < 0.0) t = 0.0; else if (t > 1.0) t = 1.0;
    }
    double qx = ax + t * dx, qy = ay + t * dy;
    double ex = px - qx, ey = py - qy;
    return ex * ex + ey * ey;
}

/* Test d'inclusion even-odd d'un point dans un polygone (coords device). */
static bool point_in_polygon(const double* c, int count, double px, double py) {
    bool in = false;
    for (int i = 0, j = count - 1; i < count; j = i++) {
        double yi = c[2 * i + 1], yj = c[2 * j + 1];
        double xi = c[2 * i],     xj = c[2 * j];
        if (((yi > py) != (yj > py)) &&
            (px < (xj - xi) * (py - yi) / (yj - yi) + xi)) {
            in = !in;
        }
    }
    return in;
}

void owl_image_fill_polygon_aa(OwlImage* img, const double* coords, int count,
                               OwlImageColor color) {
    if (!owl_image_valid(img) || !coords || count < 3) return;
    double s = img->drawScale;
    /* Copie scalée device. */
    double* c = (double*)malloc(sizeof(double) * 2 * count);
    if (!c) return;
    for (int i = 0; i < 2 * count; i++) c[i] = coords[i] * s;

    double minx = c[0], maxx = c[0], miny = c[1], maxy = c[1];
    for (int i = 1; i < count; i++) {
        double x = c[2 * i], y = c[2 * i + 1];
        if (x < minx) minx = x; if (x > maxx) maxx = x;
        if (y < miny) miny = y; if (y > maxy) maxy = y;
    }
    int ix0 = (int)floor(minx - 1.0), ix1 = (int)ceil(maxx + 1.0);
    int iy0 = (int)floor(miny - 1.0), iy1 = (int)ceil(maxy + 1.0);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > img->width  - 1) ix1 = img->width  - 1;
    if (iy1 > img->height - 1) iy1 = img->height - 1;
    for (int py = iy0; py <= iy1; py++) {
        for (int px = ix0; px <= ix1; px++) {
            /* Distance (non signée) à la frontière = min sur les arêtes. */
            double best = 1e30;
            for (int i = 0, j = count - 1; i < count; j = i++) {
                double d2 = seg_dist2((double)px, (double)py,
                                      c[2 * j], c[2 * j + 1],
                                      c[2 * i], c[2 * i + 1]);
                if (d2 < best) best = d2;
            }
            double dist = sqrt(best);
            bool inside = point_in_polygon(c, count, (double)px, (double)py);
            double d = inside ? dist : -dist;     /* signée : + dedans */
            plot_cov(img, px, py, color, 0.5 + d / (2.0 * AA_HALF));
        }
    }
    free(c);
}

void owl_image_draw_polyline_aa(OwlImage* img, const double* coords, int count,
                                OwlImageColor color, int width, bool closed) {
    if (!owl_image_valid(img) || !coords || count < 2) return;
    double s = img->drawScale;
    double w = (double)width * s;
    if (w < 1.0) w = 1.0;
    for (int i = 0; i + 1 < count; i++) {
        draw_line_aa_dev(img,
            coords[2 * i]     * s, coords[2 * i + 1] * s,
            coords[2 * i + 2] * s, coords[2 * i + 3] * s, color, w);
    }
    if (closed && count >= 3) {
        draw_line_aa_dev(img,
            coords[2 * (count - 1)] * s, coords[2 * (count - 1) + 1] * s,
            coords[0] * s,               coords[1] * s, color, w);
    }
}

void owl_image_draw_point_aa(OwlImage* img, double x, double y,
                             OwlImageColor color) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    double fx = x * s, fy = y * s;
    int ix = (int)floor(fx), iy = (int)floor(fy);
    double tx = fx - (double)ix, ty = fy - (double)iy;
    /* Répartition bilinéaire de l'unité d'encre sur les 4 pixels voisins. */
    plot_cov(img, ix,     iy,     color, (1.0 - tx) * (1.0 - ty));
    plot_cov(img, ix + 1, iy,     color, tx * (1.0 - ty));
    plot_cov(img, ix,     iy + 1, color, (1.0 - tx) * ty);
    plot_cov(img, ix + 1, iy + 1, color, tx * ty);
}

/* ================================================================
 * TEXTE (Lot I.3e) — rasterizer stb_truetype
 * ================================================================ */

bool owl_image_set_font_memory(OwlImage* img, const uint8_t* data, int size,
                               int point_size, int attrs) {
    if (!img || !data || size <= 0) return false;
    /* Copie interne pour que stbtt_fontinfo reste valide même si le
     * buffer fourni par l'appelant est libéré. */
    uint8_t* copy = (uint8_t*)malloc((size_t)size);
    if (!copy) return false;
    memcpy(copy, data, (size_t)size);
    /* Initialise la police. stbtt_InitFont prend un offset = 0 pour
     * les TTF simples ; pour les TTC (collections) il faudrait
     * énumérer via stbtt_GetFontOffsetForIndex. Pour V1 on prend
     * l'index 0 systématiquement. */
    int offset = stbtt_GetFontOffsetForIndex(copy, 0);
    if (offset < 0) offset = 0;
    stbtt_fontinfo info;
    if (!stbtt_InitFont(&info, copy, offset)) {
        free(copy);
        return false;
    }
    /* Remplacer la police existante (buffer possédé par l'image). */
    if (img->font_data) free(img->font_data);
    img->font_data      = copy;
    img->font_data_size = size;
    img->font_info      = info;
    img->font_inited    = true;
    img->font_point_size = point_size > 0 ? point_size : 12;
    img->font_attrs     = attrs;
    img->font_cache_id  = 0;  /* buffer mémoire direct, hors cache */
    return true;
}

/*  — cache de polices chargées par fichier, partagé par toutes les
 * images. Clé = (chemin, taille, attributs). Les buffers de police sont lus et
 * parsés UNE fois puis conservés : un rendu répété (frame après frame d'un Champ
 * Canevas) réutilise l'entrée sans relire ni re-parser le TTF. Le cache est
 * permanent sur la durée du process (les polices sont peu nombreuses) : les
 * stbtt_fontinfo pointent dans ses buffers, qui ne sont donc jamais déplacés ni
 * libérés tant qu'une image les référence. */
typedef struct {
    char*          path;        /* chemin possédé */
    int            point_size;
    int            attrs;
    uint8_t*       data;        /* buffer TTF/OTF possédé par le cache */
    int            data_size;
    stbtt_fontinfo info;        /* parsé une fois ; ses pointeurs visent `data` */
    int            id;          /* handle stable, >= 1 */
} OwlFontCacheEntry;

static OwlFontCacheEntry* g_font_cache = NULL;
static int                g_font_cache_count = 0;
static int                g_font_cache_cap = 0;
static int                g_font_cache_next_id = 1;

static OwlFontCacheEntry* font_cache_lookup(const char* path, int point_size,
                                            int attrs) {
    for (int i = 0; i < g_font_cache_count; i++) {
        OwlFontCacheEntry* e = &g_font_cache[i];
        if (e->point_size == point_size && e->attrs == attrs
            && e->path && strcmp(e->path, path) == 0) {
            return e;
        }
    }
    return NULL;
}

/* Charge le fichier, parse, insère une entrée de cache. NULL si échec (fichier
 * illisible ou police invalide). */
static OwlFontCacheEntry* font_cache_insert(const char* path, int point_size,
                                            int attrs) {
    FILE* f = owl_image_fopen_rb(path);
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > (1 << 28)) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if ((long)rd != sz) { free(buf); return NULL; }

    int offset = stbtt_GetFontOffsetForIndex(buf, 0);
    if (offset < 0) offset = 0;
    stbtt_fontinfo info;
    if (!stbtt_InitFont(&info, buf, offset)) { free(buf); return NULL; }

    if (g_font_cache_count >= g_font_cache_cap) {
        int newCap = g_font_cache_cap ? g_font_cache_cap * 2 : 8;
        OwlFontCacheEntry* grown = (OwlFontCacheEntry*)realloc(
            g_font_cache, (size_t)newCap * sizeof(OwlFontCacheEntry));
        if (!grown) { free(buf); return NULL; }
        g_font_cache = grown;
        g_font_cache_cap = newCap;
    }
    size_t plen = strlen(path) + 1;
    char* pcopy = (char*)malloc(plen);
    if (!pcopy) { free(buf); return NULL; }
    memcpy(pcopy, path, plen);
    OwlFontCacheEntry* e = &g_font_cache[g_font_cache_count++];
    e->path       = pcopy;
    e->point_size = point_size;
    e->attrs      = attrs;
    e->data       = buf;
    e->data_size  = (int)sz;
    e->info       = info;
    e->id         = g_font_cache_next_id++;
    return e;
}

bool owl_image_set_font_file(OwlImage* img, const char* path,
                             int point_size, int attrs) {
    if (!img || !path) return false;
    if (point_size <= 0) point_size = 12;
    OwlFontCacheEntry* e = font_cache_lookup(path, point_size, attrs);
    if (!e) e = font_cache_insert(path, point_size, attrs);
    if (!e) return false;
    /* Libère le buffer possédé par l'image le cas échéant : la police vient
     * désormais du cache (jamais libérée ici). font_info référence e->data,
     * stable pour la vie du process. */
    if (img->font_data) { free(img->font_data); img->font_data = NULL; }
    img->font_data_size  = e->data_size;
    img->font_info       = e->info;
    img->font_inited     = true;
    img->font_point_size = point_size;
    img->font_attrs      = attrs;
    img->font_cache_id   = e->id;
    return true;
}

int owl_image_font_cache_id(const OwlImage* img) {
    return img ? img->font_cache_id : 0;
}

bool owl_image_has_font(const OwlImage* img) {
    return img && img->font_inited;
}

/* ================================================================
 * CACHE DE BITMAPS DE GLYPHES
 * ================================================================
 * Sans cache, chaque appel à draw_text re-rastérisait chaque glyphe
 * depuis ses contours (stbtt_GetCodepointBitmap[Subpixel]) puis
 * libérait le bitmap. Une frame type Matrix re-rastérise ainsi les
 * mêmes ~90 caractères 60×/sec : coûteux pour rien.
 *
 * Clé = (font_cache_id, codepoint, bits du float `scale`, bucket).
 *  - font_cache_id (≥1, stable par (chemin, taille, attrs)) identifie
 *    la police parsée. Les id sont monotones, jamais réutilisés : pas
 *    d'invalidation fine nécessaire. font_cache_id == 0 (police chargée
 *    depuis un buffer mémoire direct, hors cache) => pas de mise en
 *    cache, rastérisation directe comme avant.
 *  - scale (= ScaleForPixelHeight(point_size * drawScale)) est inclus
 *    en bits bruts : drawScale peut varier par image, et deux échelles
 *    distinctes produisent des bitmaps distincts.
 *  - bucket : chemin entier => 0 (shift 0.0, appel strictement
 *    identique à l'ancien GetCodepointBitmap). Chemin sous-pixel => la
 *    partie fractionnaire de l'origine est quantifiée en 4 buckets
 *    (0, .25, .5, .75) ; l'écart de rendu reste au niveau de
 *    l'anti-aliasing des bords (cœur de trait et fond inchangés).
 *
 * Le cache POSSÈDE les bitmaps (plus de stbtt_FreeBitmap par appel sur
 * le chemin caché). Permanent sur la vie du process comme le cache de
 * police, mais borné : au-delà du cap dur il est vidé en entier
 * (flush), ce qui garantit l'absence de croissance illimitée. */

#define OWL_GLYPH_CACHE_MAX_CAP 16384

typedef struct {
    int            font_id;     /* font_cache_id, >= 1 */
    int            codepoint;
    uint32_t       scale_bits;  /* bits bruts du float scale */
    int            bucket;      /* 0..3 (0 = position entière / shift 0) */
    unsigned char* bitmap;      /* possédé ; NULL si glyphe vide (w/h == 0) */
    int            w, h;
    int            xoff, yoff;
    bool           used;
} OwlGlyphCacheEntry;

static OwlGlyphCacheEntry* g_glyph_cache = NULL;
static int                 g_glyph_cache_cap = 0;  /* puissance de 2, 0 = non alloué */
static int                 g_glyph_cache_count = 0;

static inline uint32_t glyph_hash(int font_id, int cp, uint32_t scale_bits,
                                  int bucket) {
    uint32_t h = 2166136261u;  /* FNV-1a */
    h = (h ^ (uint32_t)font_id)   * 16777619u;
    h = (h ^ (uint32_t)cp)        * 16777619u;
    h = (h ^ scale_bits)          * 16777619u;
    h = (h ^ (uint32_t)bucket)    * 16777619u;
    return h;
}

/* Rastérise un glyphe (point de rastérisation unique). bucket 0 reproduit
 * exactement l'ancien appel entier ; bucket > 0 injecte le shift sous-pixel
 * quantifié. Bitmap possédé par l'appelant. */
static unsigned char* raster_glyph(stbtt_fontinfo* info, float scale, int bucket,
                                   int cp, int* gw, int* gh, int* xoff, int* yoff) {
    if (bucket == 0) {
        return stbtt_GetCodepointBitmap(info, 0.0f, scale, cp, gw, gh, xoff, yoff);
    }
    return stbtt_GetCodepointBitmapSubpixel(info, scale, scale,
                                            (float)bucket * 0.25f, 0.0f, cp,
                                            gw, gh, xoff, yoff);
}

static void glyph_cache_flush(void) {
    if (!g_glyph_cache) return;
    for (int i = 0; i < g_glyph_cache_cap; i++) {
        if (g_glyph_cache[i].used && g_glyph_cache[i].bitmap) {
            stbtt_FreeBitmap(g_glyph_cache[i].bitmap, NULL);
        }
    }
    memset(g_glyph_cache, 0, (size_t)g_glyph_cache_cap * sizeof(OwlGlyphCacheEntry));
    g_glyph_cache_count = 0;
}

/* Double la capacité et réinsère (les bitmaps possédés suivent leur entrée,
 * pas de libération). false si l'allocation échoue. */
static bool glyph_cache_grow(void) {
    int newCap = g_glyph_cache_cap ? g_glyph_cache_cap * 2 : 256;
    OwlGlyphCacheEntry* nt =
        (OwlGlyphCacheEntry*)calloc((size_t)newCap, sizeof(OwlGlyphCacheEntry));
    if (!nt) return false;
    for (int i = 0; i < g_glyph_cache_cap; i++) {
        OwlGlyphCacheEntry* e = &g_glyph_cache[i];
        if (!e->used) continue;
        uint32_t h = glyph_hash(e->font_id, e->codepoint, e->scale_bits, e->bucket)
                     & (uint32_t)(newCap - 1);
        while (nt[h].used) h = (h + 1) & (uint32_t)(newCap - 1);
        nt[h] = *e;
    }
    free(g_glyph_cache);
    g_glyph_cache = nt;
    g_glyph_cache_cap = newCap;
    return true;
}

/* Renvoie l'entrée (hit ou miss rastérisé). NULL seulement si l'allocation
 * initiale échoue : l'appelant retombe alors sur la rastérisation directe. */
static OwlGlyphCacheEntry* glyph_cache_get(stbtt_fontinfo* info, int font_id,
                                           int cp, float scale, int bucket) {
    uint32_t scale_bits;
    memcpy(&scale_bits, &scale, sizeof(scale_bits));

    if (!g_glyph_cache) {
        g_glyph_cache = (OwlGlyphCacheEntry*)calloc(256, sizeof(OwlGlyphCacheEntry));
        if (!g_glyph_cache) return NULL;
        g_glyph_cache_cap = 256;
    }
    /* Garde le facteur de charge < 70 % (sondage linéaire). */
    if ((g_glyph_cache_count + 1) * 10 >= g_glyph_cache_cap * 7) {
        if (g_glyph_cache_cap >= OWL_GLYPH_CACHE_MAX_CAP || !glyph_cache_grow()) {
            glyph_cache_flush();
        }
    }

    uint32_t mask = (uint32_t)(g_glyph_cache_cap - 1);
    uint32_t h = glyph_hash(font_id, cp, scale_bits, bucket) & mask;
    while (g_glyph_cache[h].used) {
        OwlGlyphCacheEntry* e = &g_glyph_cache[h];
        if (e->font_id == font_id && e->codepoint == cp
            && e->scale_bits == scale_bits && e->bucket == bucket) {
            return e;  /* hit */
        }
        h = (h + 1) & mask;
    }

    /* Miss : rastérise une fois et conserve. */
    int gw = 0, gh = 0, xoff = 0, yoff = 0;
    unsigned char* bmp = raster_glyph(info, scale, bucket, cp, &gw, &gh, &xoff, &yoff);
    OwlGlyphCacheEntry* e = &g_glyph_cache[h];
    e->used       = true;
    e->font_id    = font_id;
    e->codepoint  = cp;
    e->scale_bits = scale_bits;
    e->bucket     = bucket;
    e->bitmap     = bmp;
    e->w          = gw;
    e->h          = gh;
    e->xoff       = xoff;
    e->yoff       = yoff;
    g_glyph_cache_count++;
    return e;
}

/* Composite un bitmap de glyphe (couverture 0..255) à (gx0, gy0). Logique
 * identique à l'ancien double-loop inline des deux draw_text. */
static void blit_glyph(OwlImage* img, const unsigned char* bitmap,
                       int gw, int gh, int gx0, int gy0,
                       uint8_t srcR, uint8_t srcG, uint8_t srcB, uint8_t srcA) {
    for (int gy = 0; gy < gh; gy++) {
        int py = gy0 + gy;
        if (py < 0 || py >= img->height) continue;
        for (int gx = 0; gx < gw; gx++) {
            int px = gx0 + gx;
            if (px < 0 || px >= img->width) continue;
            uint8_t intensity = bitmap[gy * gw + gx];
            if (intensity == 0) continue;
            int a = (intensity * srcA + 127) / 255;
            OwlImageColor c =
                  ((OwlImageColor)a    << 24)
                | ((OwlImageColor)srcB << 16)
                | ((OwlImageColor)srcG <<  8)
                | ((OwlImageColor)srcR);
            plot_blend(img, px, py, c);
        }
    }
}

/* Décode un codepoint UTF-8 en partant de *p. Avance *p au caractère
 * suivant. Retourne -1 sur séquence invalide (et avance d'un byte). */
static int decode_utf8(const char** p, const char* end) {
    if (!p || !*p || *p >= end) return -1;
    const unsigned char* s = (const unsigned char*)*p;
    int c = *s;
    if (c < 0x80) {
        (*p)++;
        return c;
    }
    int extra, mask;
    if      ((c & 0xE0) == 0xC0) { extra = 1; mask = 0x1F; }
    else if ((c & 0xF0) == 0xE0) { extra = 2; mask = 0x0F; }
    else if ((c & 0xF8) == 0xF0) { extra = 3; mask = 0x07; }
    else { (*p)++; return -1; }
    int cp = c & mask;
    for (int i = 0; i < extra; i++) {
        if ((const char*)(s + 1 + i) >= end) { (*p)++; return -1; }
        unsigned char nb = s[1 + i];
        if ((nb & 0xC0) != 0x80) { (*p)++; return -1; }
        cp = (cp << 6) | (nb & 0x3F);
    }
    *p += 1 + extra;
    return cp;
}

void owl_image_draw_text(OwlImage* img, int x, int y,
                         const char* utf8_text, OwlImageColor color) {
    if (!owl_image_valid(img) || !owl_image_has_font(img) || !utf8_text) return;

    /*  — échelle effective : coords d'ancrage scalées ET taille de
     * glyphe rendue à la résolution device (texte NET, pas upscalé). Les
     * fonctions de mesure (owl_image_text_width_px/height_px) restent LOGIQUES
     * (elles ne lisent pas drawScale) : parité canon + centrage correct. */
    double ds = img->drawScale;
    x = scale_coord(img, x);
    y = scale_coord(img, y);
    float scale = stbtt_ScaleForPixelHeight(&img->font_info,
                                            (float)img->font_point_size * (float)ds);
    int ascent, descent, lineGap;
    stbtt_GetFontVMetrics(&img->font_info, &ascent, &descent, &lineGap);
    int baseline = y + (int)(ascent * scale);

    /* Couleur source : on extrait R/G/B et l'alpha global. Pour
     * chaque pixel du glyphe on multiplie son intensité (0..255) par
     * cet alpha pour obtenir le composant alpha effectif. */
    uint8_t srcR = (uint8_t)(color & 0xFFu);
    uint8_t srcG = (uint8_t)((color >>  8) & 0xFFu);
    uint8_t srcB = (uint8_t)((color >> 16) & 0xFFu);
    uint8_t srcA = (uint8_t)((color >> 24) & 0xFFu);
    if (srcA == 0) srcA = 255;  /* couleur sans alpha explicite -> opaque */

    int cursor_x = x;
    const char* p   = utf8_text;
    const char* end = utf8_text + strlen(utf8_text);
    int prev_cp = 0;
    while (p < end) {
        int cp = decode_utf8(&p, end);
        if (cp < 0 || cp == 0) continue;

        /* Kerning entre le glyphe précédent et le courant. */
        if (prev_cp != 0) {
            int kern = stbtt_GetCodepointKernAdvance(&img->font_info, prev_cp, cp);
            cursor_x += (int)(kern * scale);
        }

        int adv, lsb;
        stbtt_GetCodepointHMetrics(&img->font_info, cp, &adv, &lsb);

        /* Position entière => bucket 0 (shift 0.0), bitmap pixel-identique
         * à l'ancien appel GetCodepointBitmap. Cache si la police vient du
         * cache partagé (font_cache_id != 0), sinon rastérisation directe. */
        int gw = 0, gh = 0, xoff = 0, yoff = 0;
        unsigned char* bitmap;
        bool owns = false;
        if (img->font_cache_id != 0) {
            OwlGlyphCacheEntry* e = glyph_cache_get(&img->font_info,
                img->font_cache_id, cp, scale, 0);
            if (e) {
                bitmap = e->bitmap; gw = e->w; gh = e->h;
                xoff = e->xoff; yoff = e->yoff;
            } else {
                bitmap = raster_glyph(&img->font_info, scale, 0, cp,
                                      &gw, &gh, &xoff, &yoff);
                owns = true;
            }
        } else {
            bitmap = raster_glyph(&img->font_info, scale, 0, cp,
                                  &gw, &gh, &xoff, &yoff);
            owns = true;
        }

        if (bitmap && gw > 0 && gh > 0) {
            int gx0 = cursor_x + (int)(lsb * scale) + xoff;
            int gy0 = baseline + yoff;
            blit_glyph(img, bitmap, gw, gh, gx0, gy0, srcR, srcG, srcB, srcA);
        }
        if (owns && bitmap) stbtt_FreeBitmap(bitmap, NULL);

        cursor_x += (int)(adv * scale);
        prev_cp = cp;
    }

    /* Soulignage / barré : trait horizontal sous / sur le baseline.
     * Largeur estimée depuis la police (distance baseline au descent). */
    int text_pixel_width = cursor_x - x;
    if (text_pixel_width > 0 && img->font_attrs &
        (OWL_FONT_ATTR_SOULIGNE | OWL_FONT_ATTR_BARRE)) {
        int line_thickness = (int)((float)img->font_point_size / 12.0f);
        if (line_thickness < 1) line_thickness = 1;
        OwlImageColor line_color = color;
        if (((line_color >> 24) & 0xFFu) == 0) line_color |= 0xFF000000u;
        if (img->font_attrs & OWL_FONT_ATTR_SOULIGNE) {
            int ly = baseline + (int)(-descent * scale * 0.5f);
            for (int t = 0; t < line_thickness; t++) {
                draw_line_dev(img, x, ly + t, x + text_pixel_width, ly + t,
                              line_color, 1);
            }
        }
        if (img->font_attrs & OWL_FONT_ATTR_BARRE) {
            int ly = baseline - (int)(ascent * scale * 0.30f);
            for (int t = 0; t < line_thickness; t++) {
                draw_line_dev(img, x, ly + t, x + text_pixel_width, ly + t,
                              line_color, 1);
            }
        }
    }
}

void owl_image_draw_text_subpixel(OwlImage* img, double x, int y,
                                  const char* utf8_text, OwlImageColor color) {
    if (!owl_image_valid(img) || !owl_image_has_font(img) || !utf8_text) return;

    double ds   = img->drawScale;
    double devx = x * ds;          /* abscisse device (sous-pixel) */
    y = scale_coord(img, y);
    float scale = stbtt_ScaleForPixelHeight(&img->font_info,
                                            (float)img->font_point_size * (float)ds);
    int ascent, descent, lineGap;
    stbtt_GetFontVMetrics(&img->font_info, &ascent, &descent, &lineGap);
    int baseline = y + (int)(ascent * scale);

    uint8_t srcR = (uint8_t)(color & 0xFFu);
    uint8_t srcG = (uint8_t)((color >>  8) & 0xFFu);
    uint8_t srcB = (uint8_t)((color >> 16) & 0xFFu);
    uint8_t srcA = (uint8_t)((color >> 24) & 0xFFu);
    if (srcA == 0) srcA = 255;

    float penx = (float)devx;      /* curseur device réel (fractionnaire) */
    const char* p   = utf8_text;
    const char* end = utf8_text + strlen(utf8_text);
    int prev_cp = 0;
    while (p < end) {
        int cp = decode_utf8(&p, end);
        if (cp < 0 || cp == 0) continue;

        if (prev_cp != 0) {
            int kern = stbtt_GetCodepointKernAdvance(&img->font_info, prev_cp, cp);
            penx += kern * scale;
        }

        int adv, lsb;
        stbtt_GetCodepointHMetrics(&img->font_info, cp, &adv, &lsb);

        /* Origine du glyphe = curseur + left-side bearing. Le décalage
         * sous-pixel (partie fractionnaire de cette origine) est quantifié
         * en 4 buckets (0, .25, .5, .75) pour rendre la clé de cache finie
         * tout en gardant un rendu visuellement identique : seul l'AA des
         * bords bouge d'un quart de pixel au plus, le cœur du trait non.
         * Un shift arrondi à 1.0 revient au bucket 0 du pixel suivant. */
        float gxf = penx + lsb * scale;
        int   gxi = (int)floorf(gxf);
        float sx  = gxf - (float)gxi;
        int   bucket = (int)(sx * 4.0f + 0.5f);
        if (bucket >= 4) { bucket = 0; gxi += 1; }

        int gw = 0, gh = 0, xoff = 0, yoff = 0;
        unsigned char* bitmap;
        bool owns = false;
        if (img->font_cache_id != 0) {
            OwlGlyphCacheEntry* e = glyph_cache_get(&img->font_info,
                img->font_cache_id, cp, scale, bucket);
            if (e) {
                bitmap = e->bitmap; gw = e->w; gh = e->h;
                xoff = e->xoff; yoff = e->yoff;
            } else {
                bitmap = raster_glyph(&img->font_info, scale, bucket, cp,
                                      &gw, &gh, &xoff, &yoff);
                owns = true;
            }
        } else {
            bitmap = raster_glyph(&img->font_info, scale, bucket, cp,
                                  &gw, &gh, &xoff, &yoff);
            owns = true;
        }

        if (bitmap && gw > 0 && gh > 0) {
            int gx0 = gxi + xoff;
            int gy0 = baseline + yoff;
            blit_glyph(img, bitmap, gw, gh, gx0, gy0, srcR, srcG, srcB, srcA);
        }
        if (owns && bitmap) stbtt_FreeBitmap(bitmap, NULL);

        penx += adv * scale;
        prev_cp = cp;
    }

    /* Soulignage / barré : trait horizontal (non sous-pixel, suffisant). */
    int x0 = (int)floor(devx);
    int text_pixel_width = (int)(penx + 0.5f) - x0;
    if (text_pixel_width > 0 && img->font_attrs &
        (OWL_FONT_ATTR_SOULIGNE | OWL_FONT_ATTR_BARRE)) {
        int line_thickness = (int)((float)img->font_point_size / 12.0f);
        if (line_thickness < 1) line_thickness = 1;
        OwlImageColor line_color = color;
        if (((line_color >> 24) & 0xFFu) == 0) line_color |= 0xFF000000u;
        if (img->font_attrs & OWL_FONT_ATTR_SOULIGNE) {
            int ly = baseline + (int)(-descent * scale * 0.5f);
            for (int t = 0; t < line_thickness; t++)
                draw_line_dev(img, x0, ly + t, x0 + text_pixel_width, ly + t,
                              line_color, 1);
        }
        if (img->font_attrs & OWL_FONT_ATTR_BARRE) {
            int ly = baseline - (int)(ascent * scale * 0.30f);
            for (int t = 0; t < line_thickness; t++)
                draw_line_dev(img, x0, ly + t, x0 + text_pixel_width, ly + t,
                              line_color, 1);
        }
    }
}

int owl_image_text_width_px(const OwlImage* img, const char* utf8_text) {
    if (!owl_image_valid(img) || !owl_image_has_font(img) || !utf8_text) return 0;

    /* On cast const-away pour accéder à font_info (stbtt n'a pas d'API
     * const-aware ; les appels de mesure ne mutent pas la struct). */
    OwlImage* mimg = (OwlImage*)img;
    float scale = stbtt_ScaleForPixelHeight(&mimg->font_info,
                                            (float)mimg->font_point_size);

    float cursor_x = 0.0f;
    const char* p   = utf8_text;
    const char* end = utf8_text + strlen(utf8_text);
    int prev_cp = 0;
    while (p < end) {
        int cp = decode_utf8(&p, end);
        if (cp < 0 || cp == 0) continue;

        if (prev_cp != 0) {
            int kern = stbtt_GetCodepointKernAdvance(&mimg->font_info, prev_cp, cp);
            cursor_x += kern * scale;
        }
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&mimg->font_info, cp, &adv, &lsb);
        cursor_x += adv * scale;
        prev_cp = cp;
    }
    return (int)(cursor_x + 0.5f);
}

int owl_image_text_height_px(const OwlImage* img) {
    if (!owl_image_valid(img) || !owl_image_has_font(img)) return 0;
    OwlImage* mimg = (OwlImage*)img;
    float scale = stbtt_ScaleForPixelHeight(&mimg->font_info,
                                            (float)mimg->font_point_size);
    int ascent, descent, lineGap;
    stbtt_GetFontVMetrics(&mimg->font_info, &ascent, &descent, &lineGap);
    (void)lineGap;
    /* Hauteur de glyphe = ascent - descent (descent est négatif chez
     * stbtt). On arrondit au plus proche pour exposer un entier
     * pixel-exact. */
    float h = (ascent - descent) * scale;
    if (h < 0) h = -h;
    return (int)(h + 0.5f);
}

/* ================================================================
 * TRANSFORMATIONS (Lot I.4)
 * ================================================================ */

/* Helper : échantillonne la couleur d'un pixel source en bilinéaire.
 * (sx, sy) en coordonnées flottantes. Retourne 0 (transparent) si
 * hors bornes. */
static OwlImageColor sample_bilinear(const uint8_t* pixels, int w, int h,
                                     double sx, double sy) {
    if (sx < 0 || sy < 0 || sx > w - 1 || sy > h - 1) return 0;
    int ix0 = (int)sx;
    int iy0 = (int)sy;
    int ix1 = ix0 + 1 >= w ? ix0 : ix0 + 1;
    int iy1 = iy0 + 1 >= h ? iy0 : iy0 + 1;
    double fx = sx - ix0;
    double fy = sy - iy0;
    const uint8_t* p00 = pixels + (iy0 * w + ix0) * 4;
    const uint8_t* p10 = pixels + (iy0 * w + ix1) * 4;
    const uint8_t* p01 = pixels + (iy1 * w + ix0) * 4;
    const uint8_t* p11 = pixels + (iy1 * w + ix1) * 4;
    uint8_t out[4];
    for (int c = 0; c < 4; c++) {
        double v0 = p00[c] * (1.0 - fx) + p10[c] * fx;
        double v1 = p01[c] * (1.0 - fx) + p11[c] * fx;
        out[c] = (uint8_t)(v0 * (1.0 - fy) + v1 * fy + 0.5);
    }
    return rgba8_to_color(out);
}

bool owl_image_resize_to(OwlImage* img, int newW, int newH, int options) {
    if (!owl_image_valid(img) || newW <= 0 || newH <= 0) return false;
    int oldW = img->width;
    int oldH = img->height;
    if (oldW == newW && oldH == newH) return true;

    bool homothetique = (options & OWL_RESIZE_HOMOTHETIQUE) != 0;
    bool haute_qualite = (options & OWL_RESIZE_HAUTE_QUALITE) != 0;

    /* En mode homothétique, on calcule le scale qui permet à la source
     * de tenir entièrement dans (newW, newH) en préservant le ratio.
     * Le reste est rempli avec la couleur de remplissage. */
    double scaleX, scaleY;
    int destX0 = 0, destY0 = 0;
    int destW = newW, destH = newH;
    if (homothetique) {
        double sx = (double)newW / (double)oldW;
        double sy = (double)newH / (double)oldH;
        double s = sx < sy ? sx : sy;
        destW = (int)(oldW * s + 0.5);
        destH = (int)(oldH * s + 0.5);
        if (destW < 1) destW = 1;
        if (destH < 1) destH = 1;
        destX0 = (newW - destW) / 2;
        destY0 = (newH - destH) / 2;
        scaleX = (double)oldW / (double)destW;
        scaleY = (double)oldH / (double)destH;
    } else {
        scaleX = (double)oldW / (double)newW;
        scaleY = (double)oldH / (double)newH;
    }

    size_t newBytes = (size_t)newW * (size_t)newH * 4;
    uint8_t* newPixels = (uint8_t*)malloc(newBytes);
    if (!newPixels) return false;
    /* Pré-remplissage avec la couleur de remplissage. */
    fill_pixels(newPixels, newW * newH, img->fillColor);

    /* Pour chaque pixel destination dans la zone (destX0..+destW). */
    for (int dy = 0; dy < destH; dy++) {
        int py = destY0 + dy;
        if (py < 0 || py >= newH) continue;
        double sy = (dy + 0.5) * scaleY - 0.5;
        for (int dx = 0; dx < destW; dx++) {
            int px = destX0 + dx;
            if (px < 0 || px >= newW) continue;
            double sx = (dx + 0.5) * scaleX - 0.5;
            uint8_t rgba[4];
            if (haute_qualite) {
                OwlImageColor c = sample_bilinear(img->pixels, oldW, oldH, sx, sy);
                color_to_rgba8(c, rgba);
            } else {
                int isx = (int)(sx + 0.5);
                int isy = (int)(sy + 0.5);
                if (isx < 0) isx = 0;
                if (isy < 0) isy = 0;
                if (isx >= oldW) isx = oldW - 1;
                if (isy >= oldH) isy = oldH - 1;
                const uint8_t* src = img->pixels + (isy * oldW + isx) * 4;
                rgba[0] = src[0]; rgba[1] = src[1];
                rgba[2] = src[2]; rgba[3] = src[3];
            }
            uint8_t* dst = newPixels + (py * newW + px) * 4;
            dst[0] = rgba[0]; dst[1] = rgba[1];
            dst[2] = rgba[2]; dst[3] = rgba[3];
        }
    }

    free(img->pixels);
    img->pixels = newPixels;
    img->width = newW;
    img->height = newH;
    return true;
}

bool owl_image_rotate(OwlImage* img, double angleDegrees, int options) {
    if (!owl_image_valid(img)) return false;
    int oldW = img->width;
    int oldH = img->height;
    /* Normaliser l'angle dans [0, 360). */
    double angle = fmod(angleDegrees, 360.0);
    if (angle < 0) angle += 360.0;
    if (angle == 0.0) return true;

    /* Rotation horaire (sens canon : positif = horaire). En coords
     * écran y-down, ça revient à -theta dans la convention math.
     * On utilise l'angle horaire directement dans les formules.
     *
     * Snap aux multiples exacts de 90° : sin(π) en double vaut
     * environ 1.22e-16 plutôt que 0 exact, ce qui peut faire basculer
     * les pixels en bord d'image hors limites par un epsilon. */
    double cos_a, sin_a;
    if      (angle == 0.0)              { cos_a =  1.0; sin_a =  0.0; }
    else if (angle == 90.0)             { cos_a =  0.0; sin_a =  1.0; }
    else if (angle == 180.0)            { cos_a = -1.0; sin_a =  0.0; }
    else if (angle == 270.0)            { cos_a =  0.0; sin_a = -1.0; }
    else {
        double rad = angle * 3.14159265358979323846 / 180.0;
        cos_a = cos(rad);
        sin_a = sin(rad);
    }

    /* Calculer la bounding box résultante après rotation. */
    int newW, newH;
    if (options == OWL_ROTATE_SANS_AGRANDISSEMENT ||
        options == OWL_ROTATE_ADAPTE) {
        newW = oldW;
        newH = oldH;
    } else {
        /* drDéfaut : agrandir pour contenir l'image tournée. */
        double absC = fabs(cos_a);
        double absS = fabs(sin_a);
        newW = (int)(oldW * absC + oldH * absS + 0.5);
        newH = (int)(oldW * absS + oldH * absC + 0.5);
        if (newW < 1) newW = 1;
        if (newH < 1) newH = 1;
    }

    size_t newBytes = (size_t)newW * (size_t)newH * 4;
    uint8_t* newPixels = (uint8_t*)malloc(newBytes);
    if (!newPixels) return false;
    fill_pixels(newPixels, newW * newH, img->fillColor);

    /* Centre source et centre destination. On utilise (W-1)/2 plutôt
     * que W/2 pour que la rotation soit symétrique autour du pixel
     * central : sur une image WxH, les indices vont de 0 à W-1, donc
     * le centre géométrique est à (W-1)/2.0. */
    double srcCx = (oldW - 1) / 2.0;
    double srcCy = (oldH - 1) / 2.0;
    double dstCx = (newW - 1) / 2.0;
    double dstCy = (newH - 1) / 2.0;

    /* Inverse mapping : pour chaque pixel destination, trouver le pixel
     * source correspondant. Comme la rotation horaire envoie un point
     * src vers (cos_a*x + sin_a*y, -sin_a*x + cos_a*y) en coords
     * mathématiques, l'inverse (rotation anti-horaire) envoie dst vers
     * src. En coords écran y-down on a un signe inversé donc on
     * inverse encore : on applique cos_a/sin_a directement. */
    for (int dy = 0; dy < newH; dy++) {
        for (int dx = 0; dx < newW; dx++) {
            double tx = dx - dstCx;
            double ty = dy - dstCy;
            /* Rotation inverse pour récupérer la position source. */
            double sx =  cos_a * tx + sin_a * ty + srcCx;
            double sy = -sin_a * tx + cos_a * ty + srcCy;
            if (sx < 0 || sy < 0 || sx > oldW - 1 || sy > oldH - 1) continue;
            OwlImageColor c = sample_bilinear(img->pixels, oldW, oldH, sx, sy);
            uint8_t rgba[4];
            color_to_rgba8(c, rgba);
            uint8_t* d = newPixels + (dy * newW + dx) * 4;
            d[0] = rgba[0]; d[1] = rgba[1];
            d[2] = rgba[2]; d[3] = rgba[3];
        }
    }

    free(img->pixels);
    img->pixels = newPixels;
    img->width = newW;
    img->height = newH;

    /* drAdapte : après rotation, on réduit pour revenir à la taille
     * originale. */
    if (options == OWL_ROTATE_ADAPTE && (newW != oldW || newH != oldH)) {
        owl_image_resize_to(img, oldW, oldH, OWL_RESIZE_HAUTE_QUALITE);
    }
    return true;
}

bool owl_image_crop(OwlImage* img, int x, int y, int w, int h) {
    if (!owl_image_valid(img) || w <= 0 || h <= 0) return false;
    int oldW = img->width;
    int oldH = img->height;
    size_t newBytes = (size_t)w * (size_t)h * 4;
    uint8_t* newPixels = (uint8_t*)malloc(newBytes);
    if (!newPixels) return false;
    fill_pixels(newPixels, w * h, img->fillColor);

    for (int dy = 0; dy < h; dy++) {
        int sy = y + dy;
        if (sy < 0 || sy >= oldH) continue;
        for (int dx = 0; dx < w; dx++) {
            int sx = x + dx;
            if (sx < 0 || sx >= oldW) continue;
            const uint8_t* s = img->pixels + (sy * oldW + sx) * 4;
            uint8_t* d = newPixels + (dy * w + dx) * 4;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
        }
    }
    free(img->pixels);
    img->pixels = newPixels;
    img->width = w;
    img->height = h;
    return true;
}

bool owl_image_copy_rect(OwlImage* src, OwlImage* dst,
                         int sx, int sy, int sw, int sh,
                         int dx, int dy, int dw, int dh) {
    if (!owl_image_valid(src) || !owl_image_valid(dst)) return false;
    /* Valeurs par défaut : -1 = toute la source / toute la destination. */
    if (sw < 0) sw = src->width  - sx;
    if (sh < 0) sh = src->height - sy;
    if (dw < 0) dw = sw;
    if (dh < 0) dh = sh;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return false;

    /* Pour chaque pixel destination, on map vers une position dans la
     * sous-zone source (avec rééchantillonnage bilinéaire si tailles
     * différentes). */
    double scaleX = (double)sw / (double)dw;
    double scaleY = (double)sh / (double)dh;
    for (int yy = 0; yy < dh; yy++) {
        int py = dy + yy;
        if (py < 0 || py >= dst->height) continue;
        double srcY = sy + (yy + 0.5) * scaleY - 0.5;
        for (int xx = 0; xx < dw; xx++) {
            int px = dx + xx;
            if (px < 0 || px >= dst->width) continue;
            double srcX = sx + (xx + 0.5) * scaleX - 0.5;
            OwlImageColor c = sample_bilinear(src->pixels, src->width, src->height,
                                              srcX, srcY);
            /* Écriture directe (pas d'alpha-blend pour dCopie ; pour le
             * mélange, l'utilisateur passe par dFusionne). */
            uint8_t rgba[4];
            color_to_rgba8(c, rgba);
            uint8_t* d = dst->pixels + (py * dst->width + px) * 4;
            d[0] = rgba[0]; d[1] = rgba[1];
            d[2] = rgba[2]; d[3] = rgba[3];
        }
    }
    return true;
}

bool owl_image_merge(OwlImage* dst, const OwlImage* src, int opacity) {
    if (!owl_image_valid(dst) || !owl_image_valid(src)) return false;
    if (opacity < 0)   opacity = 0;
    if (opacity > 255) opacity = 255;
    if (opacity == 0) return true;
    int w = src->width  < dst->width  ? src->width  : dst->width;
    int h = src->height < dst->height ? src->height : dst->height;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint8_t* s = src->pixels + (y * src->width + x) * 4;
            /* Module l'alpha source par l'opacité globale. */
            int srcA = (s[3] * opacity + 127) / 255;
            if (srcA == 0) continue;
            uint8_t* d = dst->pixels + (y * dst->width + x) * 4;
            /* Source-over compositing standard. */
            int dstA = d[3];
            int outA = srcA + ((dstA * (255 - srcA) + 127) / 255);
            if (outA > 255) outA = 255;
            d[0] = (uint8_t)((s[0] * srcA + d[0] * (255 - srcA) + 127) / 255);
            d[1] = (uint8_t)((s[1] * srcA + d[1] * (255 - srcA) + 127) / 255);
            d[2] = (uint8_t)((s[2] * srcA + d[2] * (255 - srcA) + 127) / 255);
            d[3] = (uint8_t)outA;
        }
    }
    return true;
}

/* ================================================================
 * EFFETS ET MODIFICATIONS DE COULEURS (Lot I.5)
 * ================================================================ */

void owl_image_invert_colors(OwlImage* img) {
    if (!owl_image_valid(img)) return;
    int n = img->width * img->height;
    for (int i = 0; i < n; i++) {
        uint8_t* p = img->pixels + i * 4;
        p[0] = 255 - p[0];
        p[1] = 255 - p[1];
        p[2] = 255 - p[2];
        /* alpha préservé */
    }
}

void owl_image_colorize(OwlImage* img, OwlImageColor color, int opacity) {
    if (!owl_image_valid(img)) return;
    if (opacity < 0)   opacity = 0;
    if (opacity > 255) opacity = 255;
    if (opacity == 0)  return;
    uint8_t srgba[4];
    color_to_rgba8(color, srgba);
    int sa = opacity;  /* l'opacité passée pilote la teinte */
    int n = img->width * img->height;
    for (int i = 0; i < n; i++) {
        uint8_t* p = img->pixels + i * 4;
        if (sa == 255) {
            p[0] = srgba[0]; p[1] = srgba[1]; p[2] = srgba[2];
        } else {
            p[0] = (uint8_t)((srgba[0] * sa + p[0] * (255 - sa) + 127) / 255);
            p[1] = (uint8_t)((srgba[1] * sa + p[1] * (255 - sa) + 127) / 255);
            p[2] = (uint8_t)((srgba[2] * sa + p[2] * (255 - sa) + 127) / 255);
        }
    }
}

void owl_image_modify_contrast(OwlImage* img, int variation) {
    if (!owl_image_valid(img)) return;
    if (variation < -100) variation = -100;
    if (variation >  100) variation =  100;
    /* factor : 1 + variation/100 ∈ [0, 2]. */
    double factor = 1.0 + (double)variation / 100.0;
    int n = img->width * img->height;
    for (int i = 0; i < n; i++) {
        uint8_t* p = img->pixels + i * 4;
        for (int c = 0; c < 3; c++) {
            double v = (p[c] - 128.0) * factor + 128.0;
            if (v < 0)   v = 0;
            if (v > 255) v = 255;
            p[c] = (uint8_t)(v + 0.5);
        }
    }
}

void owl_image_modify_opacity(OwlImage* img, double factor) {
    if (!owl_image_valid(img)) return;
    if (factor < 0) factor = 0;
    int n = img->width * img->height;
    for (int i = 0; i < n; i++) {
        uint8_t* p = img->pixels + i * 4;
        double v = p[3] * factor;
        if (v > 255) v = 255;
        p[3] = (uint8_t)(v + 0.5);
    }
}

/* Conversion RGB <-> HSL. H ∈ [0, 360), S ∈ [0, 1], L ∈ [0, 1]. */
static void rgb_to_hsl(uint8_t r, uint8_t g, uint8_t b,
                       double* h, double* s, double* l) {
    double rf = r / 255.0, gf = g / 255.0, bf = b / 255.0;
    double maxv = rf > gf ? (rf > bf ? rf : bf) : (gf > bf ? gf : bf);
    double minv = rf < gf ? (rf < bf ? rf : bf) : (gf < bf ? gf : bf);
    *l = (maxv + minv) / 2.0;
    if (maxv == minv) { *h = 0; *s = 0; return; }
    double d = maxv - minv;
    *s = (*l > 0.5) ? (d / (2.0 - maxv - minv)) : (d / (maxv + minv));
    if      (maxv == rf) *h = (gf - bf) / d + (gf < bf ? 6.0 : 0.0);
    else if (maxv == gf) *h = (bf - rf) / d + 2.0;
    else                 *h = (rf - gf) / d + 4.0;
    *h *= 60.0;
}

static double hue_to_rgb(double p, double q, double t) {
    if (t < 0)   t += 1.0;
    if (t > 1)   t -= 1.0;
    if (t < 1.0/6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5)     return q;
    if (t < 2.0/3.0) return p + (q - p) * (2.0/3.0 - t) * 6.0;
    return p;
}

static void hsl_to_rgb(double h, double s, double l,
                       uint8_t* r, uint8_t* g, uint8_t* b) {
    double rf, gf, bf;
    if (s == 0) {
        rf = gf = bf = l;
    } else {
        double q = (l < 0.5) ? (l * (1.0 + s)) : (l + s - l * s);
        double p = 2.0 * l - q;
        double hh = h / 360.0;
        rf = hue_to_rgb(p, q, hh + 1.0/3.0);
        gf = hue_to_rgb(p, q, hh);
        bf = hue_to_rgb(p, q, hh - 1.0/3.0);
    }
    int ri = (int)(rf * 255.0 + 0.5);
    int gi = (int)(gf * 255.0 + 0.5);
    int bi = (int)(bf * 255.0 + 0.5);
    if (ri < 0)   ri = 0;
    if (ri > 255) ri = 255;
    if (gi < 0)   gi = 0;
    if (gi > 255) gi = 255;
    if (bi < 0)   bi = 0;
    if (bi > 255) bi = 255;
    *r = (uint8_t)ri; *g = (uint8_t)gi; *b = (uint8_t)bi;
}

void owl_image_modify_tsl(OwlImage* img, int delta_hue,
                          int delta_saturation, int delta_lightness) {
    if (!owl_image_valid(img)) return;
    /* Variations clampées. */
    if (delta_saturation < -100) delta_saturation = -100;
    if (delta_saturation >  100) delta_saturation =  100;
    if (delta_lightness  < -100) delta_lightness  = -100;
    if (delta_lightness  >  100) delta_lightness  =  100;
    double dh = (double)delta_hue;          /* en degrés */
    double ds = delta_saturation / 100.0;   /* -1..+1 */
    double dl = delta_lightness  / 100.0;   /* -1..+1 */

    int n = img->width * img->height;
    for (int i = 0; i < n; i++) {
        uint8_t* p = img->pixels + i * 4;
        double h, s, l;
        rgb_to_hsl(p[0], p[1], p[2], &h, &s, &l);
        h = fmod(h + dh, 360.0);
        if (h < 0) h += 360.0;
        s += ds;
        if (s < 0) s = 0;
        if (s > 1) s = 1;
        l += dl;
        if (l < 0) l = 0;
        if (l > 1) l = 1;
        hsl_to_rgb(h, s, l, &p[0], &p[1], &p[2]);
    }
}

void owl_image_box_blur(OwlImage* img, int radius) {
    if (!owl_image_valid(img) || radius < 1) return;
    int w = img->width;
    int h = img->height;
    /* Buffer temporaire pour la passe horizontale → verticale. */
    size_t bytes = (size_t)w * (size_t)h * 4;
    uint8_t* tmp = (uint8_t*)malloc(bytes);
    if (!tmp) return;

    /* Passe horizontale : moyenne sur (2*radius+1) pixels. */
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int sumR = 0, sumG = 0, sumB = 0, sumA = 0, count = 0;
            for (int dx = -radius; dx <= radius; dx++) {
                int sx = x + dx;
                if (sx < 0 || sx >= w) continue;
                const uint8_t* p = img->pixels + (y * w + sx) * 4;
                sumR += p[0]; sumG += p[1]; sumB += p[2]; sumA += p[3];
                count++;
            }
            uint8_t* d = tmp + (y * w + x) * 4;
            d[0] = (uint8_t)(sumR / count);
            d[1] = (uint8_t)(sumG / count);
            d[2] = (uint8_t)(sumB / count);
            d[3] = (uint8_t)(sumA / count);
        }
    }
    /* Passe verticale : tmp → img->pixels. */
    for (int x = 0; x < w; x++) {
        for (int y = 0; y < h; y++) {
            int sumR = 0, sumG = 0, sumB = 0, sumA = 0, count = 0;
            for (int dy = -radius; dy <= radius; dy++) {
                int sy = y + dy;
                if (sy < 0 || sy >= h) continue;
                const uint8_t* p = tmp + (sy * w + x) * 4;
                sumR += p[0]; sumG += p[1]; sumB += p[2]; sumA += p[3];
                count++;
            }
            uint8_t* d = img->pixels + (y * w + x) * 4;
            d[0] = (uint8_t)(sumR / count);
            d[1] = (uint8_t)(sumG / count);
            d[2] = (uint8_t)(sumB / count);
            d[3] = (uint8_t)(sumA / count);
        }
    }
    free(tmp);
}

OwlImageColor owl_image_dominant_color(const OwlImage* img) {
    if (!owl_image_valid(img)) return 0;
    /* Couleur dominante = couleur RGB exacte la plus fréquente parmi
     * les pixels opaques (alpha != 0). Une moyenne pondérée donnerait
     * une teinte "représentative" mais pas la dominante au sens canon
     * (cas 9900 bleu + 100 vert → la moyenne tirerait vers le bleu
     * mais sans garantie, et 99% jaune + 1% magenta+cyan retournerait
     * une nuance terne).
     *
     * Comptage exact via hashmap open-addressing sur clé 24 bits (RGB).
     * Pour 10000 px typiques le coût est trivial ; pour des images plus
     * grosses la load factor reste maitrisée (capacité = next_pow2(n*2)
     * cappé à 1<<20 buckets, ~16 MB de scratch au pire). */
    int n = img->width * img->height;
    if (n <= 0) return 0;

    size_t cap = 64;
    while (cap < (size_t)n * 2 && cap < (1u << 20)) cap <<= 1;
    /* Bucket key sentinelle : 0xFFFFFFFFu = libre (RGB tient sur 24 bits
     * donc cette valeur ne collisionne jamais avec une couleur réelle). */
    typedef struct { uint32_t key; uint32_t count; } Bucket;
    Bucket* table = (Bucket*)malloc(cap * sizeof(Bucket));
    if (!table) return 0;
    for (size_t i = 0; i < cap; i++) { table[i].key = 0xFFFFFFFFu; table[i].count = 0; }
    size_t mask = cap - 1;

    uint32_t best_key   = 0;
    uint32_t best_count = 0;

    for (int i = 0; i < n; i++) {
        const uint8_t* p = img->pixels + i * 4;
        if (p[3] == 0) continue;
        uint32_t key = ((uint32_t)p[0])
                     | ((uint32_t)p[1] << 8)
                     | ((uint32_t)p[2] << 16);
        /* Hash multiplicatif Knuth — bonne distribution pour 24 bits. */
        size_t h = ((size_t)key * 2654435761u) & mask;
        for (;;) {
            if (table[h].key == 0xFFFFFFFFu) {
                table[h].key = key;
                table[h].count = 1;
                if (1u > best_count) { best_count = 1; best_key = key; }
                break;
            }
            if (table[h].key == key) {
                table[h].count++;
                if (table[h].count > best_count) {
                    best_count = table[h].count;
                    best_key   = key;
                }
                break;
            }
            h = (h + 1) & mask;
        }
    }

    free(table);
    if (best_count == 0) return 0;
    uint8_t r = (uint8_t)(best_key & 0xFF);
    uint8_t g = (uint8_t)((best_key >> 8) & 0xFF);
    uint8_t b = (uint8_t)((best_key >> 16) & 0xFF);
    /* Encoding 0xAABBGGRR (alpha forcé opaque pour la couleur de retour). */
    return ((OwlImageColor)0xFF << 24)
         | ((OwlImageColor)b   << 16)
         | ((OwlImageColor)g   <<  8)
         | ((OwlImageColor)r);
}

void owl_image_flood_fill(OwlImage* img, int x, int y,
                          OwlImageColor fill_color,
                          bool has_border, OwlImageColor border_color) {
    if (!owl_image_valid(img)) return;
    x = scale_coord(img, x);
    y = scale_coord(img, y);
    if (x < 0 || y < 0 || x >= img->width || y >= img->height) return;

    /* Couleur cible (BGR 24 bits, alpha ignoré pour la comparaison). */
    OwlImageColor target = (OwlImageColor)owl_image_get_pixel(img, x, y) & 0x00FFFFFFu;
    OwlImageColor border = border_color & 0x00FFFFFFu;
    OwlImageColor fill24 = fill_color & 0x00FFFFFFu;

    /* Si la couleur de remplissage est déjà la cible : rien à faire
     * (et évite la boucle infinie en flood fill standard). */
    if (!has_border && target == fill24) return;
    /* Si has_border et le pixel de départ est déjà sur la bordure :
     * rien à faire. */
    if (has_border && target == border) return;

    /* Pile explicite de positions à traiter. Capacité initiale
     * raisonnable, double à la demande. */
    int cap = 1024;
    int sp = 0;
    int* stack = (int*)malloc(sizeof(int) * 2 * cap);
    if (!stack) return;
    stack[2 * sp]     = x;
    stack[2 * sp + 1] = y;
    sp++;

    while (sp > 0) {
        sp--;
        int cx = stack[2 * sp];
        int cy = stack[2 * sp + 1];
        if (cx < 0 || cy < 0 || cx >= img->width || cy >= img->height) continue;
        OwlImageColor c = (OwlImageColor)owl_image_get_pixel(img, cx, cy) & 0x00FFFFFFu;
        if (has_border) {
            /* Boundary fill : on s'arrête au pixel qui a la couleur
             * border ; tous les autres sont coloriés. */
            if (c == border)   continue;
            if (c == fill24)   continue;  /* déjà rempli */
        } else {
            /* Flood fill standard : on remplit uniquement les pixels
             * de couleur target. */
            if (c != target) continue;
        }
        /* Coloriser ce pixel (alpha hérité de fill_color). */
        owl_image_set_pixel(img, cx, cy, fill_color);

        /* Pousser les 4 voisins. Re-allocation si la pile sature. */
        if (sp + 4 > cap) {
            cap *= 2;
            int* new_stack = (int*)realloc(stack, sizeof(int) * 2 * cap);
            if (!new_stack) { free(stack); return; }
            stack = new_stack;
        }
        stack[2 * sp]     = cx + 1; stack[2 * sp + 1] = cy;     sp++;
        stack[2 * sp]     = cx - 1; stack[2 * sp + 1] = cy;     sp++;
        stack[2 * sp]     = cx;     stack[2 * sp + 1] = cy + 1; sp++;
        stack[2 * sp]     = cx;     stack[2 * sp + 1] = cy - 1; sp++;
    }
    free(stack);
}

void owl_image_fill_rect_gradient(OwlImage* img, int x1, int y1,
                                  int x2, int y2,
                                  OwlImageColor c1, OwlImageColor c2,
                                  int angle) {
    if (!owl_image_valid(img)) return;
    x1 = scale_coord(img, x1); y1 = scale_coord(img, y1);
    x2 = scale_coord(img, x2); y2 = scale_coord(img, y2);
    /* Normaliser. */
    if (x1 > x2) { int t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
    /* Normaliser angle au multiple de 90° le plus proche. */
    int a = ((angle % 360) + 360) % 360;
    int dir;  /* 0=L→R, 1=T→B, 2=R→L, 3=B→T */
    if      (a < 45 || a >= 315) dir = 0;
    else if (a < 135)            dir = 1;
    else if (a < 225)            dir = 2;
    else                         dir = 3;

    uint8_t rgba1[4], rgba2[4];
    color_to_rgba8(c1, rgba1);
    color_to_rgba8(c2, rgba2);

    /* Clamp aux bornes pour la passe pixel, mais le calcul du ratio
     * doit utiliser les bornes ORIGINALES (sinon le dégradé est
     * "comprimé" au-delà des bornes de l'image). */
    int orig_x1 = x1, orig_y1 = y1, orig_x2 = x2, orig_y2 = y2;
    int cx1 = x1 < 0 ? 0 : x1;
    int cy1 = y1 < 0 ? 0 : y1;
    int cx2 = x2 >= img->width  ? img->width  - 1 : x2;
    int cy2 = y2 >= img->height ? img->height - 1 : y2;
    if (cx1 > cx2 || cy1 > cy2) return;

    int span;
    if (dir == 0 || dir == 2) span = orig_x2 - orig_x1;
    else                      span = orig_y2 - orig_y1;
    if (span <= 0) {
        /* Rectangle d'épaisseur 0 ou 1 : remplir avec c1 (coords déjà device). */
        fill_rect_dev(img, x1, y1, x2, y2, c1);
        return;
    }

    for (int y = cy1; y <= cy2; y++) {
        for (int x = cx1; x <= cx2; x++) {
            int pos;  /* position le long de l'axe du dégradé */
            switch (dir) {
                case 0: pos = x - orig_x1;            break;  /* L→R */
                case 1: pos = y - orig_y1;            break;  /* T→B */
                case 2: pos = orig_x2 - x;            break;  /* R→L */
                default:pos = orig_y2 - y;            break;  /* B→T */
            }
            /* Ratio en fixed-point [0..256] pour préserver la précision
             * sur 8 bits par canal. */
            int t = (pos * 256 + span / 2) / span;
            if (t < 0)   t = 0;
            if (t > 256) t = 256;
            uint8_t rgba[4];
            rgba[0] = (uint8_t)((rgba1[0] * (256 - t) + rgba2[0] * t) >> 8);
            rgba[1] = (uint8_t)((rgba1[1] * (256 - t) + rgba2[1] * t) >> 8);
            rgba[2] = (uint8_t)((rgba1[2] * (256 - t) + rgba2[2] * t) >> 8);
            rgba[3] = (uint8_t)((rgba1[3] * (256 - t) + rgba2[3] * t) >> 8);
            plot_blend(img, x, y, rgba8_to_color(rgba));
        }
    }
}

void owl_image_fill_rect_gradient_aa(OwlImage* img, double x1, double y1,
                                     double x2, double y2,
                                     OwlImageColor c1, OwlImageColor c2,
                                     int angle) {
    if (!owl_image_valid(img)) return;
    double s = img->drawScale;
    x1 *= s; y1 *= s; x2 *= s; y2 *= s;
    if (x1 > x2) { double t = x1; x1 = x2; x2 = t; }
    if (y1 > y2) { double t = y1; y1 = y2; y2 = t; }

    int a = ((angle % 360) + 360) % 360;
    int dir;  /* 0=L→R, 1=T→B, 2=R→L, 3=B→T */
    if      (a < 45 || a >= 315) dir = 0;
    else if (a < 135)            dir = 1;
    else if (a < 225)            dir = 2;
    else                         dir = 3;

    uint8_t rgba1[4], rgba2[4];
    color_to_rgba8(c1, rgba1);
    color_to_rgba8(c2, rgba2);

    double span = (dir == 0 || dir == 2) ? (x2 - x1) : (y2 - y1);
    if (span <= 0.0) {                       /* bbox dégénérée : c1 plein AA. */
        owl_image_fill_rect_aa(img, x1 / s, y1 / s, x2 / s, y2 / s, c1);
        return;
    }

    /* Mêmes bords d'aire que fill_rect_aa : la cellule du pixel c couvre
     * [c-0.5, c+0.5], la zone pleine s'étend de x1-0.5 à x2+0.5. */
    double rx0 = x1 - 0.5, rx1 = x2 + 0.5;
    double ry0 = y1 - 0.5, ry1 = y2 + 0.5;
    int ix0 = (int)floor(rx0), ix1 = (int)ceil(rx1);
    int iy0 = (int)floor(ry0), iy1 = (int)ceil(ry1);
    if (ix0 < 0) ix0 = 0;
    if (iy0 < 0) iy0 = 0;
    if (ix1 > img->width  - 1) ix1 = img->width  - 1;
    if (iy1 > img->height - 1) iy1 = img->height - 1;
    for (int py = iy0; py <= iy1; py++) {
        double cyl = py - 0.5, cyr = py + 0.5;
        double ovy = (cyr < ry1 ? cyr : ry1) - (cyl > ry0 ? cyl : ry0);
        if (ovy <= 0.0) continue;
        if (ovy > 1.0) ovy = 1.0;
        for (int px = ix0; px <= ix1; px++) {
            double cxl = px - 0.5, cxr = px + 0.5;
            double ovx = (cxr < rx1 ? cxr : rx1) - (cxl > rx0 ? cxl : rx0);
            if (ovx <= 0.0) continue;
            if (ovx > 1.0) ovx = 1.0;

            double pos;
            switch (dir) {
                case 0:  pos = (double)px - x1; break;  /* L→R */
                case 1:  pos = (double)py - y1; break;  /* T→B */
                case 2:  pos = x2 - (double)px; break;  /* R→L */
                default: pos = y2 - (double)py; break;  /* B→T */
            }
            double t = pos / span;
            if (t < 0.0) t = 0.0;
            if (t > 1.0) t = 1.0;
            uint8_t rgba[4];
            rgba[0] = (uint8_t)(rgba1[0] * (1.0 - t) + rgba2[0] * t + 0.5);
            rgba[1] = (uint8_t)(rgba1[1] * (1.0 - t) + rgba2[1] * t + 0.5);
            rgba[2] = (uint8_t)(rgba1[2] * (1.0 - t) + rgba2[2] * t + 0.5);
            rgba[3] = (uint8_t)(rgba1[3] * (1.0 - t) + rgba2[3] * t + 0.5);
            plot_cov(img, px, py, rgba8_to_color(rgba), ovx * ovy);
        }
    }
}
