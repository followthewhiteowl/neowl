/* Shim de cache pour le harness cli-doc-lang (tests/cli/doc_lang/run.sh).
 *
 * Probleme : 18 des 37 scanners boite-noire reclament `owl --dump-doc-html
 * <template>` sur le MEME template, et chaque rendu reconstruit un output
 * identique (~7 Mo deterministes dont la traduction EN de tous les exemples —
 * le poste dominant). Soit ~36 rendus pour un seul resultat utile.
 *
 * Ce shim se substitue a owl (chemin passe en argv[1] a chaque scanner via
 * run.sh) : pour `--dump-doc-html`, il crache le cache pre-genere une seule
 * fois par run.sh (byte-identique au vrai rendu) ; pour toute autre commande
 * (explain / list / search / ...), il relaie au vrai owl, transparent sur
 * stdout/stderr et code retour. On le compile (pas un script shell) pour que
 * _popen des scanners le lance aussi bien sous cmd.exe que sous sh.
 *
 * Env attendu (pose par run.sh) :
 *   OWL_DOC_CACHE_REAL : chemin du vrai owl (obligatoire).
 *   OWL_DOC_CACHE_FILE : chemin du cache --dump-doc-html (optionnel ; absent =
 *                        pas de cache, tout est relaye, repli transparent).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

static int cat_cache(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return 2;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) fwrite(buf, 1, n, stdout);
    fclose(f);
    return 0;
}

int main(int argc, char** argv) {
    const char* real  = getenv("OWL_DOC_CACHE_REAL");
    const char* cache = getenv("OWL_DOC_CACHE_FILE");
    if (!real || !*real) {
        fprintf(stderr, "owl_doc_cache_wrap: OWL_DOC_CACHE_REAL absent\n");
        return 2;
    }
    if (cache && *cache && argc >= 2 && strcmp(argv[1], "--dump-doc-html") == 0)
        return cat_cache(cache);

    /* Relai : on substitue argv[0] par le vrai owl, on conserve argv[1..]. */
    argv[0] = (char*)real;
#ifdef _WIN32
    {
        intptr_t rc = _spawnv(_P_WAIT, real, (const char* const*)argv);
        if (rc == -1) { perror("owl_doc_cache_wrap: spawn"); return 2; }
        return (int)rc;
    }
#else
    execv(real, argv);
    perror("owl_doc_cache_wrap: exec");
    return 2;
#endif
}
