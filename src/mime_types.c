// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* Table extension -> type MIME + reniflage d'image. Voir mime_types.h.
 *
 * Choix : type MIME "nu" (sans parametre `; charset=...`), aligne sur le
 * canon fContentType qui renvoie un jeu fini de types nommes. A ne pas
 * confondre avec owl_http_politique_type_mime (http_politique.c) qui
 * ajoute le charset car destine a un en-tete HTTP de service de fichiers
 * statiques : semantiques et usages distincts, tables separees assumees. */

#include "mime_types.h"

#include <string.h>

typedef struct { const char* ext; const char* type; } MimeRow;

/* Jeu curé, trié par extension. Extensible : ajouter une ligne. */
static const MimeRow MIME_TABLE[] = {
    /* --- images --- */
    { "apng", "image/apng" },
    { "avif", "image/avif" },
    { "bmp",  "image/bmp" },
    { "gif",  "image/gif" },
    { "heic", "image/heic" },
    { "heif", "image/heif" },
    { "ico",  "image/x-icon" },
    { "jpeg", "image/jpeg" },
    { "jpg",  "image/jpeg" },
    { "png",  "image/png" },
    { "svg",  "image/svg+xml" },
    { "tif",  "image/tiff" },
    { "tiff", "image/tiff" },
    { "webp", "image/webp" },

    /* --- texte / web --- */
    { "css",  "text/css" },
    { "csv",  "text/csv" },
    { "htm",  "text/html" },
    { "html", "text/html" },
    { "ics",  "text/calendar" },
    { "js",   "text/javascript" },
    { "md",   "text/markdown" },
    { "mjs",  "text/javascript" },
    { "txt",  "text/plain" },
    { "vtt",  "text/vtt" },

    /* --- application / documents --- */
    { "7z",   "application/x-7z-compressed" },
    { "bz2",  "application/x-bzip2" },
    { "doc",  "application/msword" },
    { "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document" },
    { "epub", "application/epub+zip" },
    { "gz",   "application/gzip" },
    { "jar",  "application/java-archive" },
    { "json", "application/json" },
    { "jsonld", "application/ld+json" },
    { "odp",  "application/vnd.oasis.opendocument.presentation" },
    { "ods",  "application/vnd.oasis.opendocument.spreadsheet" },
    { "odt",  "application/vnd.oasis.opendocument.text" },
    { "pdf",  "application/pdf" },
    { "ppt",  "application/vnd.ms-powerpoint" },
    { "pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation" },
    { "rar",  "application/vnd.rar" },
    { "rtf",  "application/rtf" },
    { "tar",  "application/x-tar" },
    { "wasm", "application/wasm" },
    { "xhtml","application/xhtml+xml" },
    { "xls",  "application/vnd.ms-excel" },
    { "xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet" },
    { "xml",  "application/xml" },
    { "zip",  "application/zip" },

    /* --- audio --- */
    { "aac",  "audio/aac" },
    { "flac", "audio/flac" },
    { "m4a",  "audio/mp4" },
    { "mid",  "audio/midi" },
    { "midi", "audio/midi" },
    { "mp3",  "audio/mpeg" },
    { "oga",  "audio/ogg" },
    { "ogg",  "audio/ogg" },
    { "opus", "audio/opus" },
    { "wav",  "audio/wav" },
    { "weba", "audio/webm" },

    /* --- video --- */
    { "avi",  "video/x-msvideo" },
    { "mkv",  "video/x-matroska" },
    { "mov",  "video/quicktime" },
    { "mp4",  "video/mp4" },
    { "mpeg", "video/mpeg" },
    { "mpg",  "video/mpeg" },
    { "ogv",  "video/ogg" },
    { "ts",   "video/mp2t" },
    { "webm", "video/webm" },
    { "wmv",  "video/x-ms-wmv" },

    /* --- polices --- */
    { "eot",  "application/vnd.ms-fontobject" },
    { "otf",  "font/otf" },
    { "ttf",  "font/ttf" },
    { "woff", "font/woff" },
    { "woff2","font/woff2" },
};

#define MIME_DEFAULT "application/octet-stream"

/* egalite insensible a la casse, les deux chaines NUL-terminees. */
static int ext_equal_ci(const char* a, const char* b) {
    for (;; a++, b++) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
        if (ca == 0) return 1;
    }
}

const char* owl_mime_type_from_path(const char* path) {
    if (!path) return MIME_DEFAULT;

    /* Dernier '.' apres le dernier separateur de chemin. */
    const char* dot = NULL;
    for (const char* p = path; *p; p++) {
        if (*p == '.') dot = p;
        else if (*p == '/' || *p == '\\') dot = NULL;
    }
    if (!dot || !dot[1]) return MIME_DEFAULT;

    const char* ext = dot + 1;
    for (size_t i = 0; i < sizeof(MIME_TABLE) / sizeof(MIME_TABLE[0]); i++) {
        if (ext_equal_ci(ext, MIME_TABLE[i].ext)) return MIME_TABLE[i].type;
    }
    return MIME_DEFAULT;
}

int owl_mime_sniff_is_image(const unsigned char* data, size_t len) {
    if (!data || len == 0) return 0;

    /* PNG : 89 50 4E 47 0D 0A 1A 0A */
    if (len >= 8 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E &&
        data[3] == 0x47 && data[4] == 0x0D && data[5] == 0x0A &&
        data[6] == 0x1A && data[7] == 0x0A) return 1;

    /* JPEG : FF D8 FF */
    if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) return 1;

    /* GIF : "GIF87a" ou "GIF89a" */
    if (len >= 6 && memcmp(data, "GIF87a", 6) == 0) return 1;
    if (len >= 6 && memcmp(data, "GIF89a", 6) == 0) return 1;

    /* BMP : "BM" */
    if (len >= 2 && data[0] == 0x42 && data[1] == 0x4D) return 1;

    /* WebP : "RIFF" .... "WEBP" */
    if (len >= 12 && memcmp(data, "RIFF", 4) == 0 &&
        memcmp(data + 8, "WEBP", 4) == 0) return 1;

    /* TIFF : "II*\0" (little-endian) ou "MM\0*" (big-endian) */
    if (len >= 4 && data[0] == 0x49 && data[1] == 0x49 &&
        data[2] == 0x2A && data[3] == 0x00) return 1;
    if (len >= 4 && data[0] == 0x4D && data[1] == 0x4D &&
        data[2] == 0x00 && data[3] == 0x2A) return 1;

    /* Icone Windows : 00 00 01 00 */
    if (len >= 4 && data[0] == 0x00 && data[1] == 0x00 &&
        data[2] == 0x01 && data[3] == 0x00) return 1;

    return 0;
}
