// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* owl_dev.c — montage `owl dev` : la GLUE d'`owl serve` (listener + pool +
 * executeur owning-VM) plus la couche de live-coding.
 *
 * Voir owl_dev.h pour le contrat. Trois ajouts par-dessus serve, aucun nouveau
 * sous-systeme reseau :
 *   - WRAPPER de reponse (dev_wrapper_rep) branche sur cfg.handler_rep a la
 *     place de l'executeur nu. Il intercepte GET /__owl_dev/reload (flux SSE
 *     tenu par le wrapper lui-meme), delegue le reste a l'executeur COURANT,
 *     puis injecte le client de reload dans les reponses text/html.
 *   - WATCH par polling mtime : un thread dedie stat() les .owl de la frontiere
 *     (~250 ms) et le sous-arbre `static/` ; une mutation declenche un reload.
 *   - RELOAD : .owl change -> recompile (nouvel executeur swappe) ; statique
 *     change -> simple `event: reload` sans recompile. Compile rouge -> l'ancien
 *     service est restaure (dernier etat vert) et l'erreur part au terminal.
 *
 * Contrainte VM mono-thread : UN SEUL executeur possede la VM
 * globale a un instant donne. Le swap est donc un arret/redemarrage SEQUENTIEL
 * (jamais deux `vm_init()` simultanes), serialise contre le traitement des
 * requetes par un verrou. Le canal SSE de reload, lui, est tenu HORS executeur
 * par le wrapper : il survit au swap (exigence forte du ticket).
 *
 * TU compiler-free (comme owl_serve.c) : net_tcp_server.h tire windows.h, dont
 * l'enum collisionne avec scanner.h (TokenType). On declare donc en extern le
 * peu dont on a besoin cote compilateur/projet. */

#include "owl_dev.h"

#include "http_exec.h"
#include "http_server.h"
#include "http_service_runtime.h"
#include "net_tcp_server.h"
#include "owl_serve.h"
#include "service_decl.h"
#include "vm.h"
#include "owl_os.h"   /* owl_opendir / owl_stat — frontiere UTF-8 */

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

/* Cote compilateur/projet : declare en extern pour garder la TU compiler-free
 * (meme contrainte que owl_serve.c). */
extern void  compiler_reset_poo_state(void);
extern char* read_file(const char* path);   /* project.c */

/* ================================================================
 * Primitives de synchronisation (plateforme)
 * ================================================================ */

#ifdef _WIN32
typedef CRITICAL_SECTION dev_mutex_t;
static void dev_mutex_init(dev_mutex_t* m)    { InitializeCriticalSection(m); }
static void dev_mutex_detruit(dev_mutex_t* m) { DeleteCriticalSection(m); }
static void dev_verrouille(dev_mutex_t* m)    { EnterCriticalSection(m); }
static void dev_deverrouille(dev_mutex_t* m)  { LeaveCriticalSection(m); }
static void dev_dort_ms(int ms)               { Sleep((DWORD)ms); }

typedef CONDITION_VARIABLE dev_cond_t;
static void dev_cond_init(dev_cond_t* c)    { InitializeConditionVariable(c); }
static void dev_cond_detruit(dev_cond_t* c) { (void)c; /* rien a liberer */ }
static void dev_cond_attend(dev_cond_t* c, dev_mutex_t* m) {
    SleepConditionVariableCS(c, m, INFINITE);
}
static void dev_cond_signale(dev_cond_t* c)  { WakeConditionVariable(c); }
#else
typedef pthread_mutex_t dev_mutex_t;
static void dev_mutex_init(dev_mutex_t* m)    { pthread_mutex_init(m, NULL); }
static void dev_mutex_detruit(dev_mutex_t* m) { pthread_mutex_destroy(m); }
static void dev_verrouille(dev_mutex_t* m)    { pthread_mutex_lock(m); }
static void dev_deverrouille(dev_mutex_t* m)  { pthread_mutex_unlock(m); }
static void dev_dort_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

typedef pthread_cond_t dev_cond_t;
static void dev_cond_init(dev_cond_t* c)    { pthread_cond_init(c, NULL); }
static void dev_cond_detruit(dev_cond_t* c) { pthread_cond_destroy(c); }
static void dev_cond_attend(dev_cond_t* c, dev_mutex_t* m) { pthread_cond_wait(c, m); }
static void dev_cond_signale(dev_cond_t* c)  { pthread_cond_signal(c); }
#endif

/* ================================================================
 * Etat du serveur de dev
 * ================================================================ */

/* Liste chainee des connexions SSE de reload tenues par le wrapper. */
typedef struct DevSse {
    OwlHttpRep*     flux;   /* refcount : +1 pour cette liste (hors transport) */
    struct DevSse*  suivant;
} DevSse;

struct OwlDevServeur {
    OwlTcpListener       listener;
    OwlTcpPool*          pool;
    OwlHttpServeurConfig cfg;

    /* Executeur COURANT (swappe au reload). Protege par exec_mx : le wrapper le
     * lit sous verrou le temps de deleguer, le reload le remplace sous verrou. */
    OwlHttpExecuteur*    executeur;
    dev_mutex_t          exec_mx;

    /*  — handoff async swap-safe. Le transport EMPRUNTE d->executeur par
     * requete flux (dev_async_emprunte, borrow_courant++) ; l'emprunt le maintient
     * en vie tant que le reacteur peut y toucher (essaie/abandonne). Au reload :
     * en_reload=1 ferme les nouveaux emprunts (le chemin synchrone prend le
     * relais sur d->executeur, inchange -> live-reload preserve), l'executeur a
     * retirer et son compteur passent en `retraite`/`borrow_retraite`, et le
     * reload ATTEND borrow_retraite==0 (condvar signalee par dev_async_rend)
     * avant arrete+libere -> jamais de depot/essaie sur un executeur libere.
     * Reload sequentiel (1 thread watch) : 2 compteurs suffisent. Tout sous
     * exec_mx (l'emprunt classe aussi route_est_flux sous verrou -> ferme la
     * course sur g_routes du reload). */
    volatile int         en_reload;
    int                  borrow_courant;   /* emprunts en vol sur d->executeur */
    int                  borrow_retraite;  /* emprunts en vol sur `retraite` */
    OwlHttpExecuteur*    retraite;          /* executeur en cours de retrait (NULL hors reload) */
    dev_cond_t           borrow_cond;       /* signalee quand un emprunt est rendu */

    /* Connexions SSE de reload (tenues hors executeur -> survivent au swap). */
    DevSse*              sse;
    dev_mutex_t          sse_mx;

    /* Frontiere a recompiler au reload (copie profonde). */
    char**  noms;
    char**  chemins;
    char**  sources_bons;   /* dernier etat VERT (restaure si recompile rouge) */
    int     nb;
    int     entree;
    int     mode_projet;

    /* Surveillance. */
    char    racine[1024];
    unsigned long long sig_owl;      /* signature mtime des .owl */
    unsigned long long sig_statique; /* signature mtime du sous-arbre static/ */

    char    service_nom[512];
    char    adresse[64];
    int     port;
    int     listener_ouvert;

#ifdef _WIN32
    HANDLE  watch_thread;
#else
    pthread_t watch_thread;
#endif
    volatile int watch_lance;
    volatile int arret;
};

/* ================================================================
 * Helpers de copie
 * ================================================================ */

static char* dev_dup(const char* s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char* d = (char*)malloc(n + 1);
    if (d) memcpy(d, s, n + 1);
    return d;
}

static void dev_libere_tableau(char** t, int n) {
    if (!t) return;
    for (int i = 0; i < n; i++) free(t[i]);
    free(t);
}

static char** dev_copie_tableau(const char* const* src, int n) {
    char** t = (char**)calloc((size_t)(n > 0 ? n : 1), sizeof(char*));
    if (!t) return NULL;
    for (int i = 0; i < n; i++) t[i] = dev_dup(src[i]);
    return t;
}

/* ================================================================
 * Signatures mtime (detection de mutation)
 * ================================================================ */

/* Empreinte d'un fichier : mtime ET TAILLE. st_mtime est a la seconde pres sur
 * la plupart des FS : une edition dans la meme seconde que la capture precedente
 * passerait inapercue. La taille capte l'append/edition independamment de
 * l'horloge (le cas du test de resilience, qui ajoute du texte). 0 si absent. */
static unsigned long long empreinte_de(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0ULL;
    return (unsigned long long)st.st_mtime * 1000003ULL
         + (unsigned long long)st.st_size;
}

/* Signature des fichiers .owl de la frontiere : somme ponderee des empreintes. */
static unsigned long long signature_owl(const OwlDevServeur* d) {
    unsigned long long s = 0;
    for (int i = 0; i < d->nb; i++) {
        s = s * 1000003ULL + empreinte_de(d->chemins[i]);
    }
    return s;
}

/* Signature du sous-arbre `static/` : recursion dirent, somme des mtimes. Zero
 * si le dossier n'existe pas (cas nominal des services sans statiques). */
static unsigned long long signature_dir(const char* dir) {
    OwlDir* dp = owl_opendir(dir);
    if (!dp) return 0ULL;
    unsigned long long s = 0;
    const char* name;
    while ((name = owl_readdir(dp)) != NULL) {
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        char chemin[1024];
        snprintf(chemin, sizeof(chemin), "%s/%s", dir, name);
        struct stat st;
        if (owl_stat(chemin, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            s = s * 1000003ULL + signature_dir(chemin);
        } else {
            s = s * 1000003ULL + (unsigned long long)st.st_mtime * 1000003ULL
              + (unsigned long long)st.st_size;
        }
    }
    owl_closedir(dp);
    return s;
}

static unsigned long long signature_statique(const OwlDevServeur* d) {
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s/static", d->racine);
    return signature_dir(dir);
}

/* ================================================================
 * Canal SSE de reload (tenu par le wrapper, hors executeur)
 * ================================================================ */

/* Pousse `event: reload` sur toutes les connexions SSE vivantes ; retire celles
 * dont le consommateur est parti (pousse -> ABANDON). */
static void sse_pousse_reload(OwlDevServeur* d) {
    static const char RELOAD[] = "event: reload\ndata: 1\n\n";
    dev_verrouille(&d->sse_mx);
    DevSse** lien = &d->sse;
    while (*lien) {
        DevSse* n = *lien;
        OwlHttpFluxStatut st =
            owl_http_rep_flux_pousse(n->flux, RELOAD, sizeof(RELOAD) - 1);
        if (st == OWL_HTTP_FLUX_ABANDON) {
            *lien = n->suivant;
            owl_http_rep_flux_relache(n->flux);  /* relache la ref de la liste */
            free(n);
        } else {
            lien = &n->suivant;
        }
    }
    dev_deverrouille(&d->sse_mx);
}

/* Cree le flux SSE, le retient pour la liste, pousse une amorce (pour que le
 * transport flush l'en-tete text/event-stream SANS attendre un reload), puis
 * enregistre la connexion. Rend le flux au transport (il le drainera). */
static OwlHttpRep* sse_ouvre(OwlDevServeur* d) {
    OwlHttpRep* f = owl_http_rep_cree_flux(200, "text/event-stream", 64 * 1024);
    if (!f) return owl_http_rep_cree_tampon(500, "text/plain", NULL, 0);
    owl_http_rep_ajoute_entete(f, "Cache-Control", "no-cache");

    /* Amorce SSE : un commentaire + hint de reconnexion. Garantit un 1er chunk
     * -> owl_http_rep_flux_attend_premier rend DONNEE -> l'en-tete part tout de
     * suite (sinon curl --max-time expirerait sans Content-Type). */
    static const char AMORCE[] = ": owl dev reload channel\nretry: 500\n\n";
    owl_http_rep_flux_pousse(f, AMORCE, sizeof(AMORCE) - 1);

    DevSse* n = (DevSse*)malloc(sizeof(DevSse));
    if (!n) return f;  /* sans suivi : le flux reste one-shot, pas de reload dessus */
    owl_http_rep_flux_retiens(f);   /* +1 : le transport ET la liste le tiennent */
    dev_verrouille(&d->sse_mx);
    n->flux    = f;
    n->suivant = d->sse;
    d->sse     = n;
    dev_deverrouille(&d->sse_mx);
    return f;
}

static void sse_ferme_tout(OwlDevServeur* d) {
    /* Terminer d'abord les flux : les drains bloques (non_vide) rendent la main,
     * ce qui permet au pool de joindre ses workers. */
    dev_verrouille(&d->sse_mx);
    for (DevSse* n = d->sse; n; n = n->suivant) {
        owl_http_rep_flux_termine(n->flux);
    }
    dev_deverrouille(&d->sse_mx);
}

static void sse_relache_tout(OwlDevServeur* d) {
    dev_verrouille(&d->sse_mx);
    DevSse* n = d->sse;
    while (n) {
        DevSse* s = n->suivant;
        owl_http_rep_flux_relache(n->flux);
        free(n);
        n = s;
    }
    d->sse = NULL;
    dev_deverrouille(&d->sse_mx);
}

/* ================================================================
 * Wrapper de reponse (dev-only)
 * ================================================================ */

/* Compare le chemin de requete (query/fragment toleres) a une route litterale. */
static int chemin_est(const char* chemin, const char* route) {
    if (!chemin) return 0;
    size_t n = strlen(route);
    if (strncmp(chemin, route, n) != 0) return 0;
    char c = chemin[n];
    return c == '\0' || c == '?' || c == '#';
}

static int est_html(const OwlHttpRep* r) {
    const char* t = owl_http_rep_type_contenu(r);
    return t && strncmp(t, "text/html", 9) == 0;
}

/* Clone une reponse bufferisee en injectant le script de reload avant le
 * dernier </body> (sinon en fin de corps). Rend une NOUVELLE reponse ; l'ancienne
 * reste a liberer par l'appelant. NULL si l'allocation echoue. */
static OwlHttpRep* injecte_reload(const OwlHttpRep* src) {
    size_t corps_len = 0;
    const char* corps = owl_http_rep_corps_tampon(src, &corps_len);
    if (!corps) return NULL;  /* rien a injecter (corps vide / non bufferise) */

    static const char SCRIPT[] =
        "<script>(function(){try{var s=new EventSource(\"/__owl_dev/reload\");"
        "s.addEventListener(\"reload\",function(){location.reload();});}"
        "catch(e){}})();</script>";
    const size_t script_len = sizeof(SCRIPT) - 1;

    /* Point d'insertion : dernier </body> (insensible a la casse), sinon fin. */
    size_t pos = corps_len;
    static const char FERME[] = "</body>";
    const size_t ferme_len = sizeof(FERME) - 1;
    if (corps_len >= ferme_len) {
        for (size_t i = corps_len - ferme_len + 1; i-- > 0; ) {
            int match = 1;
            for (size_t k = 0; k < ferme_len; k++) {
                char a = corps[i + k];
                char b = FERME[k];
                if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                if (a != b) { match = 0; break; }
            }
            if (match) { pos = i; break; }
        }
    }

    size_t total = corps_len + script_len;
    char* buf = (char*)malloc(total + 1);
    if (!buf) return NULL;
    memcpy(buf, corps, pos);
    memcpy(buf + pos, SCRIPT, script_len);
    memcpy(buf + pos + script_len, corps + pos, corps_len - pos);
    buf[total] = '\0';

    OwlHttpRep* out = owl_http_rep_cree_tampon(
        owl_http_rep_statut(src), owl_http_rep_type_contenu(src), buf, total);
    free(buf);
    if (!out) return NULL;

    /* Reporte les en-tetes de la reponse d'origine (Content-Type est deja pose
     * par cree_tampon ; les autres en-tetes applicatifs sont conserves). */
    size_t ne = owl_http_rep_nb_entetes(src);
    for (size_t i = 0; i < ne; i++) {
        owl_http_rep_ajoute_entete(out, owl_http_rep_entete_nom(src, i),
                                        owl_http_rep_entete_valeur(src, i));
    }
    return out;
}

static OwlHttpRep* dev_wrapper_rep(const OwlHttpRequete* req, void* user) {
    OwlDevServeur* d = (OwlDevServeur*)user;

    /* 1. Endpoint SSE de reload : le wrapper le sert lui-meme (hors executeur). */
    if (chemin_est(req->chemin, "/__owl_dev/reload")) {
        return sse_ouvre(d);
    }

    /* 2. Delegation a l'executeur COURANT (sous verrou : le reload peut le
     * swapper entre deux requetes). */
    dev_verrouille(&d->exec_mx);
    OwlHttpExecuteur* x = d->executeur;
    OwlHttpRep* rep = owl_http_exec_handler_rep(req, x);
    dev_deverrouille(&d->exec_mx);

    /* 3. Injection dev-only du client de reload dans les pages text/html. */
    if (rep && est_html(rep)) {
        OwlHttpRep* inj = injecte_reload(rep);
        if (inj) { owl_http_rep_libere(rep); rep = inj; }
    }
    return rep;
}

/* ================================================================
 * Vtable provider d'executeur async
 *
 * Pose sur cfg.async_emprunte/async_rend : le transport emprunte un executeur
 * par requete flux au lieu de lire un pointeur fixe (executeur_async) que le
 * swap de reload rendrait stale. TOUT se fait sous exec_mx (sérialisé contre
 * reload_recompile), ce qui ferme aussi la course sur g_routes de
 * route_est_flux (lu ici sous verrou).
 * ================================================================ */

/* Emprunte l'executeur courant pour une route flux. Rend NULL (chemin synchrone)
 * hors route flux OU pendant un reload : dans les deux cas la requete retombe sur
 * dev_wrapper_rep, sur. L'emprunt accorde (borrow_courant++) empeche la liberation
 * de d->executeur jusqu'au rendu correspondant. */
static OwlHttpExecuteur* dev_async_emprunte(void* user, const OwlHttpRequete* req) {
    OwlDevServeur* d = (OwlDevServeur*)user;
    dev_verrouille(&d->exec_mx);
    OwlHttpExecuteur* x = NULL;
    if (!d->en_reload && d->executeur &&
        owl_http_service_route_est_flux(req->methode, req->chemin)) {
        x = d->executeur;
        d->borrow_courant++;
    }
    dev_deverrouille(&d->exec_mx);
    return x;
}

/* Rend un emprunt : decremente le compteur de l'executeur correspondant (le
 * `retraite` en cours de drain, sinon le courant) et signale le reload qui
 * attend borrow_retraite==0. */
static void dev_async_rend(void* user, OwlHttpExecuteur* x) {
    OwlDevServeur* d = (OwlDevServeur*)user;
    dev_verrouille(&d->exec_mx);
    if (x == d->retraite) {
        if (d->borrow_retraite > 0) d->borrow_retraite--;
    } else {
        if (d->borrow_courant > 0) d->borrow_courant--;
    }
    dev_cond_signale(&d->borrow_cond);
    dev_deverrouille(&d->exec_mx);
}

/* ================================================================
 * Compilation / executeur
 * ================================================================ */

/* Construit un executeur service-mode sur les `sources` donnees (copie profonde
 * par cree()) ET le demarre (compile sur son thread). Rend l'executeur demarre
 * en VERT, ou NULL en rouge (compilation echouee -> erreurs deja au terminal) /
 * allocation.
 *
 * Reset du registre compile-time AVANT la compilation : les registres service
 * (compile-time + runtime) sont globaux et NE sont PAS liberes entre deux
 * executeurs. Sans reset, la 2e compilation voit "service deja declare". C'est
 * exactement ce que fait owl_serve avant son unique executeur ; dev le refait a
 * chaque reload. L'ancien executeur doit etre ARRETE avant (une seule VM). */
static OwlHttpExecuteur* cree_et_demarre(const OwlDevServeur* d,
                                         const char* const* sources) {
    compiler_reset_poo_state();

    OwlHttpExecConfig xc;
    owl_http_exec_config_defaut(&xc);
    xc.file_profondeur    = 32;
    xc.plafond_attente_ms = 30000;
    xc.projet_noms        = (const char* const*)d->noms;
    xc.projet_chemins     = (const char* const*)d->chemins;
    xc.projet_sources     = sources;
    xc.projet_nb          = d->nb;
    xc.projet_entree      = d->entree;
    xc.projet_mode        = d->mode_projet;
    xc.service_mode       = 1;

    OwlHttpExecuteur* x = owl_http_executeur_cree(&xc);
    if (!x) return NULL;
    if (!owl_http_executeur_demarre(x)) {
        /* demarre() a deja arrete le thread sur echec de compile ; on libere. */
        owl_http_executeur_libere(x);
        return NULL;
    }
    return x;
}

/* Relit tous les fichiers de la frontiere depuis le disque. Rend un tableau de
 * sources fraiches (a liberer via dev_libere_tableau) ou NULL si une lecture
 * echoue (fichier supprime en cours de run -> traite comme un reload rouge). */
static char** relit_sources(const OwlDevServeur* d) {
    char** s = (char**)calloc((size_t)(d->nb > 0 ? d->nb : 1), sizeof(char*));
    if (!s) return NULL;
    for (int i = 0; i < d->nb; i++) {
        s[i] = read_file(d->chemins[i]);
        if (!s[i]) { dev_libere_tableau(s, d->nb); return NULL; }
    }
    return s;
}

/* Recompile+swap sur mutation d'un .owl. Sequentiel (une seule VM a la fois) :
 * arrete l'ancien executeur, demarre le nouveau sur les sources fraiches. Vert
 * -> le nouvel executeur devient courant et `fresh` devient le dernier etat bon.
 * Rouge -> restaure un executeur sur le DERNIER ETAT VERT et laisse l'erreur au
 * terminal (l'ancien contenu reste servi). */
static void reload_recompile(OwlDevServeur* d) {
    char** fresh = relit_sources(d);
    if (!fresh) {
        fprintf(stderr, "owl dev : erreur de lecture d'un fichier surveille — "
                        "service precedent conserve\n");
        fflush(stderr);
        return;
    }

    dev_verrouille(&d->exec_mx);

    /*  — DRAIN des emprunts async avant de toucher l'ancien executeur.
     * Un jeton flux emprunte maintient son executeur en vie (le reacteur peut
     * encore y faire essaie/abandonne) : arrete+libere ici provoquerait un UAF.
     * en_reload=1 ferme les nouveaux emprunts (dev_async_emprunte rend NULL ->
     * chemin synchrone), d->executeur RESTE l'ancien pendant le drain (le
     * synchrone continue de servir -> live-reload preserve). On bascule le
     * compteur courant en `retraite` et on attend qu'il retombe a 0 (condvar
     * signalee par dev_async_rend). Serialisation par exec_mx : un emprunt
     * compte avant relache du verrou empeche ce drain d'avancer, donc libere
     * n'arrive JAMAIS tant que le reacteur peut toucher l'executeur. */
    d->en_reload       = 1;
    d->retraite        = d->executeur;
    d->borrow_retraite = d->borrow_courant;
    d->borrow_courant  = 0;
    while (d->borrow_retraite > 0) {
        dev_cond_attend(&d->borrow_cond, &d->exec_mx);
    }
    d->retraite = NULL;   /* plus aucun emprunt en vol : ce pointeur va etre libere */

    /* Une seule VM a la fois : on arrete l'ancien AVANT de demarrer le nouveau. */
    owl_http_executeur_arrete(d->executeur);
    owl_http_executeur_libere(d->executeur);
    d->executeur = NULL;

    OwlHttpExecuteur* nx = cree_et_demarre(d, (const char* const*)fresh);
    if (nx) {
        d->executeur = nx;
        d->en_reload = 0;
        dev_libere_tableau(d->sources_bons, d->nb);
        d->sources_bons = fresh;   /* nouvel etat vert de reference */
        dev_deverrouille(&d->exec_mx);
        fprintf(stdout, "owl dev : rechargement (compilation OK)\n");
        fflush(stdout);
        sse_pousse_reload(d);
        return;
    }

    /* Rouge : restaure un executeur sur le DERNIER ETAT VERT pour que le service
     * reste debout (l'ancien contenu continue d'etre servi). */
    dev_libere_tableau(fresh, d->nb);
    OwlHttpExecuteur* rec = cree_et_demarre(d, (const char* const*)d->sources_bons);
    d->executeur = rec;   /* NULL si meme le dernier etat vert echoue (503, jamais un crash) */
    d->en_reload = 0;
    dev_deverrouille(&d->exec_mx);

    fprintf(stderr, "owl dev : erreur de compilation — service precedent "
                    "conserve (voir ci-dessus)\n");
    fflush(stderr);
}

/* ================================================================
 * Thread de watch (polling mtime)
 * ================================================================ */

static void watch_boucle(OwlDevServeur* d) {
    while (!d->arret && !owl_tcp_server_arret_demande()) {
        dev_dort_ms(250);
        if (d->arret || owl_tcp_server_arret_demande()) break;

        unsigned long long so = signature_owl(d);
        unsigned long long ss = signature_statique(d);

        if (so != d->sig_owl) {
            d->sig_owl = so;
            reload_recompile(d);
            /* La recompile a pu toucher les montages statiques : resynchronise. */
            d->sig_statique = signature_statique(d);
        } else if (ss != d->sig_statique) {
            d->sig_statique = ss;
            fprintf(stdout, "owl dev : rechargement (fichier statique modifie)\n");
            fflush(stdout);
            sse_pousse_reload(d);   /* statique : pas de recompile */
        }
    }
}

#ifdef _WIN32
static DWORD WINAPI watch_thread_fn(LPVOID arg) {
    watch_boucle((OwlDevServeur*)arg);
    return 0;
}
#else
static void* watch_thread_fn(void* arg) {
    watch_boucle((OwlDevServeur*)arg);
    return NULL;
}
#endif

/* ================================================================
 * Cycle de vie
 * ================================================================ */

static void err_pose(char* err_out, size_t cap, const char* msg) {
    if (!err_out || cap == 0) return;
    size_t n = strlen(msg);
    if (n >= cap) n = cap - 1;
    memcpy(err_out, msg, n);
    err_out[n] = '\0';
}

/* Lit la liste des services declares (apres une compilation reussie, registre
 * vivant). Retourne le nombre ecrit. */
static int liste_services(char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    int sc = owl_service_registry_count();
    size_t used = 0;
    int written = 0;
    for (int i = 0; i < sc; i++) {
        OwlServiceDecl* s = owl_service_registry_at(i);
        const char* nm = (s && s->name) ? s->name : NULL;
        if (!nm) continue;
        const char* sep = (written > 0) ? ", " : "";
        int r = snprintf(out + used, cap - used, "%s%s", sep, nm);
        if (r < 0) break;
        if ((size_t)r >= cap - used) { used = cap - 1; break; }
        used += (size_t)r;
        written++;
    }
    return written;
}

OwlDevServeur* owl_dev_demarre(const OwlDevOptions* opts, FILE* out,
                               char* err_out, size_t err_out_cap) {
    if (err_out && err_out_cap > 0) err_out[0] = '\0';
    if (!opts || opts->nb <= 0 || !opts->sources ||
        opts->entree < 0 || opts->entree >= opts->nb) {
        err_pose(err_out, err_out_cap, "owl dev : projet absent ou invalide");
        return NULL;
    }

    /* --- 1. Compilation de validation (capture le nom du service AVANT bind).
     * Partage l'exact chemin d'`owl serve` : laisse la VM vivante en succes. --- */
    OwlServeProjet vp = {
        .noms = opts->noms, .chemins = opts->chemins, .sources = opts->sources,
        .nb = opts->nb, .entree = opts->entree, .mode_projet = opts->mode_projet,
    };
    int svc = owl_serve_compile_projet(&vp, NULL, err_out, err_out_cap);
    if (svc < 0) return NULL;   /* err_out rempli, VM deja liberee */

    char nom[512];
    int nb_services = (svc >= 1) ? liste_services(nom, sizeof(nom)) : 0;
    vm_free();                    /* noms copies ; registres plus necessaires ici */

    if (svc < 1) {
        compiler_reset_poo_state();
        err_pose(err_out, err_out_cap,
                 "owl dev : aucun service a servir (aucun ServiceREST declare)");
        return NULL;
    }
    /* Remet le registre compile-time a zero : l'executeur recompile sur son
     * thread (sinon "service deja declare"). */
    compiler_reset_poo_state();

    OwlDevServeur* d = (OwlDevServeur*)calloc(1, sizeof(*d));
    if (!d) {
        err_pose(err_out, err_out_cap, "owl dev : allocation impossible");
        return NULL;
    }
    dev_mutex_init(&d->exec_mx);
    dev_mutex_init(&d->sse_mx);
    dev_cond_init(&d->borrow_cond);

    d->nb          = opts->nb;
    d->entree      = opts->entree;
    d->mode_projet = opts->mode_projet;
    d->noms        = dev_copie_tableau(opts->noms, opts->nb);
    d->chemins     = dev_copie_tableau(opts->chemins, opts->nb);
    d->sources_bons= dev_copie_tableau(opts->sources, opts->nb);
    snprintf(d->racine, sizeof(d->racine), "%s",
             opts->racine ? opts->racine : ".");
    snprintf(d->service_nom, sizeof(d->service_nom), "%s", nom);

    if (!d->noms || !d->chemins || !d->sources_bons) {
        err_pose(err_out, err_out_cap, "owl dev : allocation impossible");
        owl_dev_libere(d);
        return NULL;
    }

    /* --- 2. Bind du listener reel --- */
    const char* adr = (opts->bind_adr && opts->bind_adr[0]) ? opts->bind_adr
                                                            : "127.0.0.1";
    bool non_loopback = (strcmp(adr, "127.0.0.1") != 0 && strcmp(adr, "::1") != 0);
    if (!owl_tcp_listener_ouvre(&d->listener, adr, opts->port, 64, non_loopback)) {
        char buf[256];
        const char* raison = owl_tcp_listener_erreur(&d->listener);
        snprintf(buf, sizeof(buf), "owl dev : ecoute impossible sur %s:%d (%s)",
                 adr, opts->port, (raison && raison[0]) ? raison : "port deja pris ?");
        err_pose(err_out, err_out_cap, buf);
        owl_dev_libere(d);
        return NULL;
    }
    d->listener_ouvert = 1;
    snprintf(d->adresse, sizeof(d->adresse), "%s", adr);
    d->port = owl_tcp_listener_port(&d->listener);

    /* --- 3. Executeur initial (sur l'etat vert valide) --- */
    d->executeur = cree_et_demarre(d, (const char* const*)d->sources_bons);
    if (!d->executeur) {
        err_pose(err_out, err_out_cap, "owl dev : demarrage de l'executeur impossible");
        owl_dev_libere(d);
        return NULL;
    }

    /* --- 4. Transport : pool de workers derriere le WRAPPER dev --- */
    owl_http_serveur_config_defaut(&d->cfg);
    d->cfg.handler_rep      = dev_wrapper_rep;
    d->cfg.handler_rep_user = d;

    /*  — couche 2 (handoff async des routes flux) swap-safe via le vtable
     * provider : les routes flux migrent au reacteur (le worker se libere), le
     * statique/HTML/JSON reste synchrone keep-alive. executeur_async RESTE NULL
     * (le pointeur fixe legacy serait stale au reload) -> c'est l'emprunt drainé
     * qui concilie le handoff avec le swap. */
    d->cfg.async_provider_user = d;
    d->cfg.async_emprunte      = dev_async_emprunte;
    d->cfg.async_rend          = dev_async_rend;

    OwlTcpPoolConfig pcfg;
    owl_tcp_pool_config_defaut(&pcfg);
    pcfg.nb_workers     = 4;
    pcfg.connexions_max = 16;

    d->pool = owl_http_serveur_pool_demarre(&d->listener, &d->cfg, &pcfg);
    if (!d->pool) {
        err_pose(err_out, err_out_cap, "owl dev : demarrage du pool impossible");
        owl_dev_libere(d);
        return NULL;
    }

    /* Signatures initiales : le watch ne doit pas declencher au 1er tour. */
    d->sig_owl      = signature_owl(d);
    d->sig_statique = signature_statique(d);

    /* --- 5. Thread de watch --- */
#ifdef _WIN32
    d->watch_thread = CreateThread(NULL, 0, watch_thread_fn, d, 0, NULL);
    d->watch_lance  = (d->watch_thread != NULL);
#else
    d->watch_lance  = (pthread_create(&d->watch_thread, NULL, watch_thread_fn, d) == 0);
#endif

    if (out) {
        const char* label = (nb_services > 1) ? "Services" : "Service";
        fprintf(out, "%s %s en ecoute sur http://%s:%d (owl dev)\n",
                label, d->service_nom, d->adresse, d->port);
        fprintf(out, "  live-reload actif : /__owl_dev/reload (injecte dans les pages HTML)\n");
        fflush(out);
    }
    return d;
}

void owl_dev_attend(OwlDevServeur* d) {
    if (!d) return;
    while (!owl_tcp_server_arret_demande()) {
        dev_dort_ms(50);
    }
}

void owl_dev_libere(OwlDevServeur* d) {
    if (!d) return;

    /* 1. Arreter le watch (plus de reload concurrent au teardown). */
    d->arret = 1;
    if (d->watch_lance) {
#ifdef _WIN32
        WaitForSingleObject(d->watch_thread, INFINITE);
        CloseHandle(d->watch_thread);
#else
        pthread_join(d->watch_thread, NULL);
#endif
        d->watch_lance = 0;
    }

    /* 2. Terminer les flux SSE : debloque les drains -> le pool peut joindre. */
    sse_ferme_tout(d);

    /* 3. Arreter le transport (joint les workers, dont ceux qui drainaient SSE). */
    if (d->pool) { owl_tcp_pool_arrete(d->pool); d->pool = NULL; }

    /* 4. Relacher les refs de liste des SSE (le transport a relache les siennes). */
    sse_relache_tout(d);

    /* 5. Arreter l'executeur courant (+ un `retraite` residuel defensif : le
     * watch est deja joint, donc reload_recompile a termine et remis retraite a
     * NULL en regle generale — on couvre le cas d'un drain interrompu). */
    if (d->retraite && d->retraite != d->executeur) {
        owl_http_executeur_arrete(d->retraite);
        owl_http_executeur_libere(d->retraite);
    }
    d->retraite = NULL;
    if (d->executeur) {
        owl_http_executeur_arrete(d->executeur);
        owl_http_executeur_libere(d->executeur);
        d->executeur = NULL;
    }

    if (d->listener_ouvert) { owl_tcp_listener_ferme(&d->listener); d->listener_ouvert = 0; }

    dev_libere_tableau(d->noms, d->nb);
    dev_libere_tableau(d->chemins, d->nb);
    dev_libere_tableau(d->sources_bons, d->nb);

    dev_cond_detruit(&d->borrow_cond);
    dev_mutex_detruit(&d->exec_mx);
    dev_mutex_detruit(&d->sse_mx);
    free(d);
}
