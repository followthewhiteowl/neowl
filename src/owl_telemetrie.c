// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* owl_telemetrie.c — moteur d'export de telemetrie OTLP/HTTP+JSON.
 *
 * Voir owl_telemetrie.h pour la regle d'or d'isolation GC. En resume :
 * ce fichier tourne dans un thread tiers et n'a AUCUN droit sur la VM.
 * Toute allocation est libc (malloc/realloc/free), jamais owl_realloc.
 *
 * Decoupage :
 *   0. Primitives de synchronisation (hx-style, thin wrapper local)
 *   1. Etat global + file plate bornee (ring buffer)
 *   2. String builder libc
 *   3. Agregation + serialisation OTLP/JSON
 *   4. Transport (endpoint, proxy, TLS)
 *   5. Thread exporteur + API publique
 */

#include "owl_telemetrie.h"

#include "net_tcp.h"       /* winsock2 (Windows) -> inclus AVANT windows.h */
#include "net_tcp_tls.h"
#include "owl_os.h"        /* owl_getenv — frontiere UTF-8 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <mbedtls/base64.h>

#ifdef _WIN32
  #include <winsock2.h>
  #include <windows.h>
  typedef CRITICAL_SECTION   hx_mutex_t;
  typedef CONDITION_VARIABLE hx_cond_t;
  typedef HANDLE             hx_thread_t;
#else
  #include <pthread.h>
  #include <time.h>
  #include <errno.h>
  #include <sys/socket.h>   /* setsockopt / SO_RCVTIMEO */
  #include <sys/time.h>     /* struct timeval */
  #include <unistd.h>       /* sysconf (_SC_NPROCESSORS_ONLN) */
  #include <sys/utsname.h>  /* uname (architecture, version OS) */
  #if defined(__linux__)
    #include <sys/sysinfo.h> /* sysinfo (RAM totale) */
  #elif defined(__APPLE__) || defined(__FreeBSD__)
    #include <sys/sysctl.h>  /* sysctlbyname (hw.*) */
  #endif
  typedef pthread_mutex_t hx_mutex_t;
  typedef pthread_cond_t  hx_cond_t;
  typedef pthread_t       hx_thread_t;
#endif

/* ================================================================
 * 0. Primitives de synchronisation.
 *
 * Repliquees ici (le wrapper hx_* de http_exec.c est static, non
 * exporte) : ~20 lignes, meme forme exacte. ms < 0 = attente infinie.
 * ================================================================ */

#ifdef _WIN32
static void hx_mutex_init(hx_mutex_t* m)    { InitializeCriticalSection(m); }
static void hx_mutex_detruit(hx_mutex_t* m) { DeleteCriticalSection(m); }
static void hx_verrouille(hx_mutex_t* m)    { EnterCriticalSection(m); }
static void hx_deverrouille(hx_mutex_t* m)  { LeaveCriticalSection(m); }
static void hx_cond_init(hx_cond_t* c)      { InitializeConditionVariable(c); }
static void hx_cond_detruit(hx_cond_t* c)   { (void)c; }
static void hx_cond_signale(hx_cond_t* c)   { WakeAllConditionVariable(c); }
static void hx_cond_attend(hx_cond_t* c, hx_mutex_t* m, int ms) {
    SleepConditionVariableCS(c, m, (DWORD)(ms < 0 ? INFINITE : ms));
}
#else
static void hx_mutex_init(hx_mutex_t* m)    { pthread_mutex_init(m, NULL); }
static void hx_mutex_detruit(hx_mutex_t* m) { pthread_mutex_destroy(m); }
static void hx_verrouille(hx_mutex_t* m)    { pthread_mutex_lock(m); }
static void hx_deverrouille(hx_mutex_t* m)  { pthread_mutex_unlock(m); }
static void hx_cond_init(hx_cond_t* c)      { pthread_cond_init(c, NULL); }
static void hx_cond_detruit(hx_cond_t* c)   { pthread_cond_destroy(c); }
static void hx_cond_signale(hx_cond_t* c)   { pthread_cond_broadcast(c); }
static void hx_cond_attend(hx_cond_t* c, hx_mutex_t* m, int ms) {
    if (ms < 0) { pthread_cond_wait(c, m); return; }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec  += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(c, m, &ts);
}
#endif

/* Horloge monotone en millisecondes (deadline de flush borne). */
static uint64_t hx_now_ms(void) {
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
#endif
}

/* Horloges du thread VM — voir owl_telemetrie.h. Plates, hors
 * tas OWL : appelables depuis le thread VM sans violer la regle d'or. */
uint64_t owl_telemetrie_vm_now_us(void) {
#ifdef _WIN32
    static LONGLONG freq = 0;
    if (freq == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq = f.QuadPart;
    }
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint64_t)((c.QuadPart * 1000000LL) / freq);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
#endif
}

uint64_t owl_telemetrie_vm_now_unix_ns(void) {
#ifdef _WIN32
    /* FILETIME : 100 ns depuis 1601-01-01. Decalage vers l'epoque unix
     * (1970) = 11644473600 s. */
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    t -= 116444736000000000ULL;          /* -> 100 ns depuis 1970 */
    return t * 100ULL;                   /* -> ns */
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

/* ================================================================
 * 1. Etat global + file plate bornee.
 * ================================================================ */

/* Enregistrement C PLAT qui franchit la frontiere VM -> exporteur.
 * `nom` est strdup'e a la pousse, libere apres serialisation. AUCUN
 * Obj* ni Value : c'est toute la regle d'or. */
typedef struct {
    char*    nom;
    uint64_t duree_us;
    uint64_t ts_ns;
} TeleEvent;

/* Capacite de file par defaut : ~4 k evenements en attente d'un lot
 * couvrent une fenetre de flush de 5 s a plusieurs centaines d'appels/s
 * sans drop, pour ~0,1 Mo (TeleEvent plat). Intervalle de flush 5 s :
 * compromis latence d'observabilite / taille de lot / charge collecteur,
 * aligne sur la periode d'export OTLP usuelle. Timeout reseau 5 s :
 * applique a la connexion ET a la lecture de reponse (cf. SO_RCVTIMEO). */
#define TELE_FILE_CAP_DEFAUT    4096
#define TELE_FLUSH_MS_DEFAUT    5000
#define TELE_TIMEOUT_DEFAUT_MS  5000

static struct {
    OwlTelemetrieConfig cfg;
    int        inited;

    hx_mutex_t qmx;
    hx_cond_t  qcond;        /* push / stop / flush -> thread */
    hx_cond_t  flush_cond;   /* thread -> waiters de flush() */

    TeleEvent* ring;
    size_t     cap, tete, queue, nb;

    uint64_t   flush_req;    /* generation demandee par flush() */
    uint64_t   flush_done;   /* generation drainee+emise par le thread */
    int        stop;

    uint64_t   dropped;
    uint64_t   batches;

    int        thread_running;
    hx_thread_t thread;
} g;

/* ================================================================
 * 2. String builder libc (JAMAIS owl_realloc).
 * ================================================================ */

typedef struct { char* data; size_t len, cap; } SB;

static void sb_init(SB* b) { b->data = NULL; b->len = 0; b->cap = 0; }
static void sb_free(SB* b) { free(b->data); b->data = NULL; b->len = b->cap = 0; }

static int sb_reserve(SB* b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 0;
    size_t nc = b->cap ? b->cap * 2 : 1024;
    while (nc < b->len + extra + 1) nc *= 2;
    char* nd = (char*)realloc(b->data, nc);
    if (!nd) return -1;
    b->data = nd; b->cap = nc;
    return 0;
}

static int sb_append(SB* b, const char* s, size_t n) {
    if (sb_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

static int sb_puts(SB* b, const char* s) { return sb_append(b, s, strlen(s)); }

static int sb_printf(SB* b, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[512];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n < sizeof(tmp)) return sb_append(b, tmp, (size_t)n);
    /* Debordement : alloue a la bonne taille. */
    char* big = (char*)malloc((size_t)n + 1);
    if (!big) return -1;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    int rc = sb_append(b, big, (size_t)n);
    free(big);
    return rc;
}

/* Emet une chaine JSON entre guillemets, en echappant ce qui doit l'etre. */
static int sb_json_str(SB* b, const char* s) {
    if (sb_puts(b, "\"") != 0) return -1;
    for (const char* p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        switch (c) {
            case '"':  if (sb_puts(b, "\\\"") != 0) return -1; break;
            case '\\': if (sb_puts(b, "\\\\") != 0) return -1; break;
            case '\n': if (sb_puts(b, "\\n")  != 0) return -1; break;
            case '\r': if (sb_puts(b, "\\r")  != 0) return -1; break;
            case '\t': if (sb_puts(b, "\\t")  != 0) return -1; break;
            default:
                if (c < 0x20) {
                    if (sb_printf(b, "\\u%04x", c) != 0) return -1;
                } else {
                    if (sb_append(b, (const char*)&c, 1) != 0) return -1;
                }
        }
    }
    return sb_puts(b, "\"");
}

/* ================================================================
 * 3. Agregation + serialisation OTLP/JSON.
 *
 * Chaque lot est une fenetre DELTA : les evenements draines sont replies
 * en une metrique Sum (compteur d'appels, monotone) et une metrique
 * Histogram (distribution des durees) par traitement distinct, plus un
 * compteur global d'evenements perdus.
 * ================================================================ */

/* Plafond de cardinalite par lot : 256 traitements distincts couvrent
 * largement une app reelle ; au-dela, les series excedentaires fondent
 * dans la derniere (perte de cardinalite bornee, jamais de debordement
 * memoire ni d'explosion de serie cote collecteur). */
#define TELE_MAX_SERIES  256
/* Bornes d'histogramme en echelle log decimale (1ms..1s) : couvre du
 * traitement trivial a la requete lente, granularite suffisante pour un
 * profil de latence sans multiplier les buckets. */
#define TELE_NB_BORNES   4          /* -> 5 buckets */
static const double TELE_BORNES_US[TELE_NB_BORNES] = {
    1000.0, 10000.0, 100000.0, 1000000.0   /* 1ms, 10ms, 100ms, 1s */
};

typedef struct {
    char     nom[128];
    uint64_t count;
    double   somme_us;
    uint64_t buckets[TELE_NB_BORNES + 1];
    uint64_t t_min, t_max;
} TeleSerie;

static int serie_bucket(double duree_us) {
    for (int i = 0; i < TELE_NB_BORNES; i++)
        if (duree_us <= TELE_BORNES_US[i]) return i;
    return TELE_NB_BORNES;
}

/* Agrege n evenements en au plus TELE_MAX_SERIES series. Les evenements
 * au-dela de la capacite de series sont fondus dans la derniere (perte
 * de cardinalite bornee, jamais de debordement memoire). */
static int agrege(const TeleEvent* ev, size_t n, TeleSerie* series, int max) {
    int ns = 0;
    for (size_t i = 0; i < n; i++) {
        const char* nom = ev[i].nom ? ev[i].nom : "";
        int idx = -1;
        for (int k = 0; k < ns; k++)
            if (strcmp(series[k].nom, nom) == 0) { idx = k; break; }
        if (idx < 0) {
            if (ns < max) {
                idx = ns++;
                memset(&series[idx], 0, sizeof(series[idx]));
                snprintf(series[idx].nom, sizeof(series[idx].nom), "%s", nom);
                series[idx].t_min = ev[i].ts_ns;
                series[idx].t_max = ev[i].ts_ns;
            } else {
                idx = max - 1;   /* fusion dans la derniere serie */
            }
        }
        TeleSerie* s = &series[idx];
        s->count++;
        s->somme_us += (double)ev[i].duree_us;
        s->buckets[serie_bucket((double)ev[i].duree_us)]++;
        if (ev[i].ts_ns < s->t_min) s->t_min = ev[i].ts_ns;
        if (ev[i].ts_ns > s->t_max) s->t_max = ev[i].ts_ns;
    }
    return ns;
}

/* Attributs de ressource + un attribut de point {traitement: nom}. */
static int emet_attr(SB* b, const char* cle, const char* valeur) {
    if (sb_puts(b, "{\"key\":") != 0) return -1;
    if (sb_json_str(b, cle) != 0) return -1;
    if (sb_puts(b, ",\"value\":{\"stringValue\":") != 0) return -1;
    if (sb_json_str(b, valeur) != 0) return -1;
    return sb_puts(b, "}}");
}

/* Système d'exploitation hôte, convention OTel os.type (minuscules). Compile-
 * time : aucune détection runtime, la cible est fixée à la compilation. */
static const char* tele_os_type(void) {
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "darwin";
#elif defined(__linux__)
    return "linux";
#else
    return "unknown";
#endif
}

/* Emet un attribut ressource a valeur entiere (OTLP JSON : intValue est une
 * chaine d'entier 64 bits). */
static int emet_attr_int(SB* b, const char* cle, uint64_t valeur) {
    if (sb_puts(b, "{\"key\":") != 0) return -1;
    if (sb_json_str(b, cle) != 0) return -1;
    if (sb_printf(b, ",\"value\":{\"intValue\":\"%llu\"}}",
                  (unsigned long long)valeur) != 0) return -1;
    return 0;
}

/* ================================================================
 * Attributs materiel non-identifiants (gate OWL_CAPTURE_MATERIEL).
 *
 * ANONYMAT — invariant : UNIQUEMENT du materiel agrege. JAMAIS de hostname,
 * nom de machine, adresse MAC, n° de serie ni UUID machine. On ne lit que
 * l'architecture, une description d'OS, le nombre de coeurs logiques et la RAM
 * totale — rien qui ne singularise une machine.
 *
 * Collecte 100 % OS/libc (GetNativeSystemInfo/GlobalMemoryStatusEx, uname/
 * sysconf/sysinfo, sysctl) : aucun acces au tas OWL, donc appelable depuis le
 * thread exporteur sans violer la regle d'or. Chaque champ non recueilli reste
 * vide / 0 et n'est PAS emis (degradation propre, jamais de crash).
 *
 * host.arch / os.description sont des attributs ressource OTel canoniques ;
 * host.cpu.count et host.memory.total sont des extensions OWL dans le meme
 * espace de noms (OTel n'a pas d'attribut ressource canonique pour ces deux
 * mesures). host.arch est normalise vers l'enumere OTel (amd64/arm64/x86/
 * arm32) ; une valeur inconnue est laissee telle quelle. */
typedef struct {
    char     arch[32];        /* "" si inconnu */
    char     os_desc[256];    /* "" si inconnu */
    uint64_t cpu_count;       /* 0 si inconnu */
    uint64_t ram_octets;      /* 0 si inconnu */
} TeleMateriel;

/* Normalise un identifiant d'architecture machine (uname) vers l'enumere
 * host.arch OTel. Repli : copie bornee de la valeur brute. Confine au non-
 * Windows : cote Windows l'architecture vient de GetNativeSystemInfo, deja
 * normalisee, et ce helper serait inutilise (-Werror=unused-function). */
#if !defined(_WIN32)
static void tele_arch_normalise(char* dst, size_t cap, const char* brut) {
    const char* v = brut;
    if (strcmp(brut, "x86_64") == 0 || strcmp(brut, "amd64") == 0 ||
        strcmp(brut, "AMD64")  == 0 || strcmp(brut, "x64")   == 0)      v = "amd64";
    else if (strcmp(brut, "aarch64") == 0 || strcmp(brut, "arm64") == 0) v = "arm64";
    else if (strcmp(brut, "i386") == 0 || strcmp(brut, "i686") == 0 ||
             strcmp(brut, "x86")  == 0)                                   v = "x86";
    else if (strncmp(brut, "armv", 4) == 0 || strcmp(brut, "arm") == 0)   v = "arm32";
    snprintf(dst, cap, "%s", v);
}
#endif

static void tele_collecte_materiel(TeleMateriel* hw) {
    memset(hw, 0, sizeof(*hw));

#if defined(_WIN32)
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    switch (si.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64: snprintf(hw->arch, sizeof(hw->arch), "amd64"); break;
        case PROCESSOR_ARCHITECTURE_ARM64: snprintf(hw->arch, sizeof(hw->arch), "arm64"); break;
        case PROCESSOR_ARCHITECTURE_INTEL: snprintf(hw->arch, sizeof(hw->arch), "x86");   break;
        case PROCESSOR_ARCHITECTURE_ARM:   snprintf(hw->arch, sizeof(hw->arch), "arm32"); break;
        default: break;
    }
    hw->cpu_count = (uint64_t)si.dwNumberOfProcessors;

    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) hw->ram_octets = (uint64_t)ms.ullTotalPhys;

    /* Version reelle via RtlGetVersion (ntdll) : GetVersionEx ment sous
     * manifeste de compat. Aucun lien supplementaire (resolution dynamique). */
    typedef LONG (WINAPI *RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn rtl = nt ? (RtlGetVersionFn)(void*)GetProcAddress(nt, "RtlGetVersion") : NULL;
    if (rtl) {
        RTL_OSVERSIONINFOW vi;
        memset(&vi, 0, sizeof(vi));
        vi.dwOSVersionInfoSize = sizeof(vi);
        if (rtl(&vi) == 0) {
            snprintf(hw->os_desc, sizeof(hw->os_desc), "Windows %lu.%lu.%lu",
                     (unsigned long)vi.dwMajorVersion,
                     (unsigned long)vi.dwMinorVersion,
                     (unsigned long)vi.dwBuildNumber);
        }
    }
    if (hw->os_desc[0] == '\0') snprintf(hw->os_desc, sizeof(hw->os_desc), "Windows");

#else
    struct utsname un;
    if (uname(&un) == 0) {
        tele_arch_normalise(hw->arch, sizeof(hw->arch), un.machine);
    #if defined(__linux__)
        /* PRETTY_NAME d'/etc/os-release si disponible, sinon sysname+release. */
        FILE* f = fopen("/etc/os-release", "r");   /* narrow-ok */
        if (f) {
            char ligne[256];
            while (fgets(ligne, sizeof(ligne), f)) {
                if (strncmp(ligne, "PRETTY_NAME=", 12) == 0) {
                    char* v = ligne + 12;
                    if (*v == '"') v++;
                    size_t l = strlen(v);
                    while (l > 0 && (v[l-1] == '\n' || v[l-1] == '"')) v[--l] = '\0';
                    snprintf(hw->os_desc, sizeof(hw->os_desc), "%s", v);
                    break;
                }
            }
            fclose(f);
        }
        if (hw->os_desc[0] == '\0')
            snprintf(hw->os_desc, sizeof(hw->os_desc), "%s %s", un.sysname, un.release);
    #else
        snprintf(hw->os_desc, sizeof(hw->os_desc), "%s %s", un.sysname, un.release);
    #endif
    }

    long nproc = sysconf(_SC_NPROCESSORS_ONLN);
    if (nproc > 0) hw->cpu_count = (uint64_t)nproc;

    #if defined(__linux__)
        struct sysinfo inf;
        if (sysinfo(&inf) == 0)
            hw->ram_octets = (uint64_t)inf.totalram * (uint64_t)inf.mem_unit;
    #elif defined(__APPLE__) || defined(__FreeBSD__)
        uint64_t memsize = 0;
        size_t sz = sizeof(memsize);
        if (sysctlbyname("hw.memsize", &memsize, &sz, NULL, 0) == 0)
            hw->ram_octets = memsize;
    #endif
#endif
}

/* Construit le corps OTLP/JSON. Retourne 0 et remplit `out` (a sb_free),
 * -1 sur OOM. */
static int serialise(const TeleEvent* ev, size_t n, uint64_t dropped, SB* out) {
    TeleSerie* series = (TeleSerie*)malloc(sizeof(TeleSerie) * TELE_MAX_SERIES);
    if (!series) return -1;
    int ns = agrege(ev, n, series, TELE_MAX_SERIES);

    uint64_t t_min = ns ? series[0].t_min : 0;
    uint64_t t_max = ns ? series[0].t_max : 0;
    for (int i = 1; i < ns; i++) {
        if (series[i].t_min < t_min) t_min = series[i].t_min;
        if (series[i].t_max > t_max) t_max = series[i].t_max;
    }

    SB* b = out;
    sb_init(b);
    int rc = 0;
    #define P(...)   do { if (sb_printf(b, __VA_ARGS__) != 0) { rc = -1; goto fin; } } while (0)
    #define S(s)     do { if (sb_puts(b, (s)) != 0)          { rc = -1; goto fin; } } while (0)

    S("{\"resourceMetrics\":[{\"resource\":{\"attributes\":[");
    if (emet_attr(b, "service.name",
                  g.cfg.service_nom[0] ? g.cfg.service_nom : "owl") != 0) { rc = -1; goto fin; }
    if (g.cfg.service_version[0]) {
        S(",");
        if (emet_attr(b, "service.version", g.cfg.service_version) != 0) { rc = -1; goto fin; }
    }
    /* Attributs ressource toujours émis : identité du SDK (OWL + version du
     * runtime) et système d'exploitation hôte. Convention OTel. */
    S(",");
    if (emet_attr(b, "telemetry.sdk.name", "owl") != 0) { rc = -1; goto fin; }
    S(",");
    if (emet_attr(b, "telemetry.sdk.version", OWL_VERSION) != 0) { rc = -1; goto fin; }
    S(",");
    if (emet_attr(b, "os.type", tele_os_type()) != 0) { rc = -1; goto fin; }
    /* Attributs materiel DETAILLES : emis uniquement si la portee de capture
     * inclut le drapeau materiel (sinon le drapeau serait un no-op). Tous
     * non-identifiants (cf. tele_collecte_materiel) ; chaque champ absent est
     * omis (degradation propre). */
    if (g.cfg.capture & OWL_CAPTURE_MATERIEL) {
        TeleMateriel hw;
        tele_collecte_materiel(&hw);
        if (hw.arch[0]) {
            S(",");
            if (emet_attr(b, "host.arch", hw.arch) != 0) { rc = -1; goto fin; }
        }
        if (hw.os_desc[0]) {
            S(",");
            if (emet_attr(b, "os.description", hw.os_desc) != 0) { rc = -1; goto fin; }
        }
        if (hw.cpu_count) {
            S(",");
            if (emet_attr_int(b, "host.cpu.count", hw.cpu_count) != 0) { rc = -1; goto fin; }
        }
        if (hw.ram_octets) {
            S(",");
            if (emet_attr_int(b, "host.memory.total", hw.ram_octets) != 0) { rc = -1; goto fin; }
        }
    }
    if (g.cfg.environnement[0]) {
        S(",");
        if (emet_attr(b, "deployment.environment", g.cfg.environnement) != 0) { rc = -1; goto fin; }
    }
    if (g.cfg.user_id[0]) {
        S(",");
        if (emet_attr(b, "enduser.id", g.cfg.user_id) != 0) { rc = -1; goto fin; }
    }
    S("]},\"scopeMetrics\":[{\"scope\":{\"name\":\"owl.telemetrie\",\"version\":\"1\"},\"metrics\":[");

    /* --- Metrique Sum : nombre d'appels par traitement (DELTA, monotone) --- */
    S("{\"name\":\"owl.traitement.appels\",\"unit\":\"1\",\"sum\":{"
      "\"aggregationTemporality\":1,\"isMonotonic\":true,\"dataPoints\":[");
    for (int i = 0; i < ns; i++) {
        if (i) S(",");
        S("{\"attributes\":[");
        if (emet_attr(b, "traitement", series[i].nom) != 0) { rc = -1; goto fin; }
        P("],\"startTimeUnixNano\":\"%llu\",\"timeUnixNano\":\"%llu\",\"asInt\":\"%llu\"}",
          (unsigned long long)series[i].t_min, (unsigned long long)series[i].t_max,
          (unsigned long long)series[i].count);
    }
    S("]}}");

    /* --- Metrique Histogram : distribution des durees (us) --- */
    S(",{\"name\":\"owl.traitement.duree\",\"unit\":\"us\",\"histogram\":{"
      "\"aggregationTemporality\":1,\"dataPoints\":[");
    for (int i = 0; i < ns; i++) {
        if (i) S(",");
        S("{\"attributes\":[");
        if (emet_attr(b, "traitement", series[i].nom) != 0) { rc = -1; goto fin; }
        P("],\"startTimeUnixNano\":\"%llu\",\"timeUnixNano\":\"%llu\",\"count\":\"%llu\",\"sum\":%.6g,"
          "\"bucketCounts\":[",
          (unsigned long long)series[i].t_min, (unsigned long long)series[i].t_max,
          (unsigned long long)series[i].count, series[i].somme_us);
        for (int k = 0; k <= TELE_NB_BORNES; k++)
            P("%s\"%llu\"", k ? "," : "", (unsigned long long)series[i].buckets[k]);
        S("],\"explicitBounds\":[");
        for (int k = 0; k < TELE_NB_BORNES; k++)
            P("%s%.0f", k ? "," : "", TELE_BORNES_US[k]);
        S("]}");
    }
    S("]}}");

    /* --- Metrique Sum : evenements perdus (saturation de file) --- */
    P(",{\"name\":\"owl.telemetrie.evenements_perdus\",\"unit\":\"1\",\"sum\":{"
      "\"aggregationTemporality\":1,\"isMonotonic\":true,\"dataPoints\":[{"
      "\"startTimeUnixNano\":\"%llu\",\"timeUnixNano\":\"%llu\",\"asInt\":\"%llu\"}]}}",
      (unsigned long long)t_min, (unsigned long long)t_max,
      (unsigned long long)dropped);

    S("]}]}]}");

    #undef P
    #undef S
fin:
    free(series);
    if (rc != 0) sb_free(b);
    return rc;
}

/* ================================================================
 * 4. Transport.
 * ================================================================ */

static int tele_timeout_connexion(void) {
    return g.cfg.timeout_connexion_ms > 0 ? g.cfg.timeout_connexion_ms
                                          : TELE_TIMEOUT_DEFAUT_MS;
}
static int tele_timeout_reponse(void) {
    return g.cfg.timeout_reponse_ms > 0 ? g.cfg.timeout_reponse_ms
                                        : TELE_TIMEOUT_DEFAUT_MS;
}

/* Borne les recv sur une socket DEJA connectee (SO_RCVTIMEO). Sans ca,
 * un collecteur/proxy qui accepte puis ne repond jamais bloquerait le
 * thread exporteur sans fin dans recv() — et, via flush(), le thread
 * principal au teardown. L'exporteur possede sa propre socket : regler
 * l'option dessus reste local a ce fichier (pas de contrat partage
 * net_tcp/stdlib_http touche). ms <= 0 -> pas de borne. */
static void tele_borne_recv(owl_socket_fd_t fd, int ms) {
    if (ms <= 0) return;
#ifdef _WIN32
    DWORD to = (DWORD)ms;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
#else
    struct timeval tv;
    tv.tv_sec  = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

typedef struct {
    int  is_https;
    char host[256];
    int  port;
    char path[512];   /* sans "/v1/metrics", deja normalise (sans / final) */
} Endpoint;

static int parse_endpoint(const char* url, Endpoint* ep) {
    memset(ep, 0, sizeof(*ep));
    const char* p = url;
    if (strncmp(p, "https://", 8) == 0) { ep->is_https = 1; p += 8; }
    else if (strncmp(p, "http://", 7) == 0) { ep->is_https = 0; p += 7; }
    else return -1;

    const char* slash = strchr(p, '/');
    const char* hp_end = slash ? slash : (p + strlen(p));
    const char* colon = memchr(p, ':', hp_end - p);
    size_t hlen = colon ? (size_t)(colon - p) : (size_t)(hp_end - p);
    if (hlen == 0 || hlen >= sizeof(ep->host)) return -1;
    memcpy(ep->host, p, hlen);
    ep->host[hlen] = '\0';

    ep->port = ep->is_https ? 443 : 80;
    if (colon) {
        int port = atoi(colon + 1);
        if (port > 0 && port <= 65535) ep->port = port;
    }

    /* Chemin de base : tout ce qui suit l'hote, sans / final. */
    if (slash && *slash) {
        snprintf(ep->path, sizeof(ep->path), "%s", slash);
        size_t pl = strlen(ep->path);
        while (pl > 1 && ep->path[pl - 1] == '/') ep->path[--pl] = '\0';
        if (strcmp(ep->path, "/") == 0) ep->path[0] = '\0';
    }
    return 0;
}

/* --- Proxy (replica minimal de la logique de stdlib_http.c) --- */

typedef struct {
    int  valid;
    char host[256];
    int  port;
    char user[128];
    char pass[128];
} ProxyInfo;

static int parse_proxy(const char* url, ProxyInfo* out) {
    memset(out, 0, sizeof(*out));
    if (!url || !*url) return -1;
    const char* p = url;
    const char* end = url + strlen(url);
    if (strncmp(p, "http://", 7) == 0) p += 7;

    const char* at = memchr(p, '@', end - p);
    if (at) {
        const char* colon = memchr(p, ':', at - p);
        size_t ul = colon ? (size_t)(colon - p) : (size_t)(at - p);
        size_t pl = colon ? (size_t)(at - colon - 1) : 0;
        if (ul < sizeof(out->user)) { memcpy(out->user, p, ul); out->user[ul] = '\0'; }
        if (colon && pl < sizeof(out->pass)) { memcpy(out->pass, colon + 1, pl); out->pass[pl] = '\0'; }
        p = at + 1;
    }
    const char* slash = memchr(p, '/', end - p);
    const char* hp_end = slash ? slash : end;
    const char* colon = memchr(p, ':', hp_end - p);
    size_t hl = colon ? (size_t)(colon - p) : (size_t)(hp_end - p);
    if (hl == 0 || hl >= sizeof(out->host)) return -1;
    memcpy(out->host, p, hl);
    out->host[hl] = '\0';
    out->port = 8080;
    if (colon) {
        int port = atoi(colon + 1);
        if (port > 0 && port <= 65535) out->port = port;
    }
    out->valid = 1;
    return 0;
}

static int host_in_no_proxy(const char* host, const char* nopx) {
    if (!nopx || !*nopx) return 0;
    size_t hlen = strlen(host);
    const char* p = nopx;
    const char* end = nopx + strlen(nopx);
    while (p < end) {
        const char* comma = memchr(p, ',', end - p);
        const char* tok = p;
        size_t tlen = comma ? (size_t)(comma - p) : (size_t)(end - p);
        while (tlen > 0 && (*tok == ' ' || *tok == '\t')) { tok++; tlen--; }
        while (tlen > 0 && (tok[tlen - 1] == ' ' || tok[tlen - 1] == '\t')) tlen--;
        if (tlen > 0) {
            if (tlen == 1 && tok[0] == '*') return 1;
            if (tlen == hlen && strncasecmp(host, tok, tlen) == 0) return 1;
            if (tok[0] == '.' && hlen > tlen &&
                strncasecmp(host + (hlen - tlen), tok, tlen) == 0) return 1;
            if (tok[0] != '.' && hlen > tlen + 1 &&
                host[hlen - tlen - 1] == '.' &&
                strncasecmp(host + (hlen - tlen), tok, tlen) == 0) return 1;
        }
        p = comma ? comma + 1 : end;
    }
    return 0;
}

/* Resout le proxy effectif. Precedence (alignee curl, cf. stdlib_http.c) :
 * no_proxy explicite > proxy explicite > no_proxy env > proxy env > direct.
 * Retourne 1 si un proxy est actif, 0 sinon. */
static int resolve_proxy(const Endpoint* ep, ProxyInfo* px) {
    const char* opt_proxy   = g.cfg.proxy[0]    ? g.cfg.proxy    : NULL;
    const char* opt_noproxy = g.cfg.no_proxy[0] ? g.cfg.no_proxy : NULL;

    if (opt_noproxy && host_in_no_proxy(ep->host, opt_noproxy)) return 0;
    if (opt_proxy) return parse_proxy(opt_proxy, px) == 0 ? 1 : 0;

    const char* env_no = owl_getenv("no_proxy");
    if (!env_no) env_no = owl_getenv("NO_PROXY");
    if (env_no && host_in_no_proxy(ep->host, env_no)) return 0;

    const char* env = NULL;
    if (ep->is_https) { env = owl_getenv("https_proxy"); if (!env) env = owl_getenv("HTTPS_PROXY"); }
    if (!env) { env = owl_getenv("http_proxy"); if (!env) env = owl_getenv("HTTP_PROXY"); }
    if (!env || !*env) return 0;
    return parse_proxy(env, px) == 0 ? 1 : 0;
}

static int proxy_auth_header(const ProxyInfo* px, char* out, size_t cap) {
    out[0] = '\0';
    if (px->user[0] == '\0' && px->pass[0] == '\0') return 0;
    char up[260];
    int upl = snprintf(up, sizeof(up), "%s:%s", px->user, px->pass);
    if (upl <= 0 || upl >= (int)sizeof(up)) return -1;
    unsigned char b64[400];
    size_t b64_len = 0;
    if (mbedtls_base64_encode(b64, sizeof(b64), &b64_len,
                              (unsigned char*)up, (size_t)upl) != 0) return -1;
    snprintf(out, cap, "Proxy-Authorization: Basic %.*s\r\n", (int)b64_len, (char*)b64);
    return 0;
}

/* Envoie un CONNECT sur la socket TCP (claire) vers le proxy et lit la
 * reponse. Retourne 0 si un 2xx bien forme a ete lu. Exige "HTTP/1." et
 * un statut a trois chiffres dans 200..299 (ne pas rejouer les laxites
 * corrigees cote client HTTP). */
static int proxy_connect_tunnel(OwlTcpSocket* s, const ProxyInfo* px,
                                const char* target_host, int target_port) {
    tele_borne_recv(s->fd, tele_timeout_reponse());  /* lecture CONNECT bornee */
    char auth[512];
    if (proxy_auth_header(px, auth, sizeof(auth)) != 0) return -1;
    char req[1024];
    int n = snprintf(req, sizeof(req),
                     "CONNECT %s:%d HTTP/1.1\r\nHost: %s:%d\r\n%s\r\n",
                     target_host, target_port, target_host, target_port, auth);
    if (n <= 0 || n >= (int)sizeof(req)) return -1;
    if (owl_tcp_send(s, req, (size_t)n) != n) return -1;

    char buf[2048];
    size_t len = 0;
    int fini = 0;
    while (!fini) {
        for (size_t i = 3; i < len; i++)
            if (buf[i - 3] == '\r' && buf[i - 2] == '\n' &&
                buf[i - 1] == '\r' && buf[i] == '\n') { fini = 1; break; }
        if (fini) break;
        if (len >= sizeof(buf) - 1) return -1;
        int k = owl_tcp_recv(s, buf + len, sizeof(buf) - 1 - len);
        if (k <= 0) return -1;
        len += (size_t)k;
    }
    buf[len] = '\0';
    if (strncmp(buf, "HTTP/1.", 7) != 0) return -1;
    const char* sp = memchr(buf, ' ', len);
    if (!sp) return -1;
    sp++;
    if (!(sp[0] >= '0' && sp[0] <= '9' && sp[1] >= '0' && sp[1] <= '9' &&
          sp[2] >= '0' && sp[2] <= '9' && sp[3] == ' ')) return -1;
    int statut = (sp[0] - '0') * 100 + (sp[1] - '0') * 10 + (sp[2] - '0');
    return (statut >= 200 && statut < 300) ? 0 : -1;
}

/* Connexion ouverte : soit TLS, soit TCP clair. */
typedef struct {
    int          is_tls;
    OwlTcpSocket tcp;
    OwlTlsSocket tls;
} TeleConn;

static int conn_send(TeleConn* c, const char* buf, size_t len) {
    if (c->is_tls) return owl_tls_send(&c->tls, buf, len) == (int)len ? 0 : -1;
    return owl_tcp_send(&c->tcp, buf, len) == (int)len ? 0 : -1;
}
static int conn_recv(TeleConn* c, char* buf, size_t len) {
    return c->is_tls ? owl_tls_recv(&c->tls, buf, len) : owl_tcp_recv(&c->tcp, buf, len);
}
static void conn_close(TeleConn* c) {
    if (c->is_tls) owl_tls_close(&c->tls);
    else owl_tcp_close(&c->tcp);
}
static owl_socket_fd_t conn_fd(TeleConn* c) {
    return c->is_tls ? c->tls.tcp.fd : c->tcp.fd;
}

/* Etablit la connexion vers l'endpoint (direct ou via proxy, clair ou
 * TLS). `via_proxy_clair` rend 1 quand la requete doit porter l'URI
 * absolue (proxy forward HTTP). Retourne 0 sur succes. */
static int conn_open(TeleConn* c, const Endpoint* ep, int* via_proxy_clair) {
    *via_proxy_clair = 0;
    int to = tele_timeout_connexion();
    const char* ca = g.cfg.ca_path[0] ? g.cfg.ca_path : NULL;

    ProxyInfo px;
    int use_proxy = resolve_proxy(ep, &px);

    if (!use_proxy) {
        if (ep->is_https) {
            c->is_tls = 1;
            owl_tls_init(&c->tls);
            if (!owl_tls_connect(&c->tls, ep->host, ep->port, g.cfg.verify_level,
                                 to, ca, NULL, NULL)) { owl_tls_close(&c->tls); return -1; }
        } else {
            c->is_tls = 0;
            owl_tcp_init(&c->tcp);
            if (!owl_tcp_connect(&c->tcp, ep->host, ep->port, to)) return -1;
        }
        return 0;
    }

    if (ep->is_https) {
        c->is_tls = 1;
        owl_tls_init(&c->tls);
        if (!owl_tcp_connect(&c->tls.tcp, px.host, px.port, to)) { owl_tls_close(&c->tls); return -1; }
        if (proxy_connect_tunnel(&c->tls.tcp, &px, ep->host, ep->port) != 0) {
            owl_tls_close(&c->tls); return -1;
        }
        if (!owl_tls_start_tls(&c->tls, ep->host, g.cfg.verify_level, ca)) {
            owl_tls_close(&c->tls); return -1;
        }
        return 0;
    }

    /* HTTP clair via proxy forward : URI absolue. */
    c->is_tls = 0;
    owl_tcp_init(&c->tcp);
    if (!owl_tcp_connect(&c->tcp, px.host, px.port, to)) return -1;
    *via_proxy_clair = 1;
    /* Les identifiants proxy sont portes par l'en-tete, pose plus bas. */
    return 0;
}

/* POST le corps OTLP vers l'endpoint. Retourne 0 si un 2xx est revenu. */
static int transport_post(const Endpoint* ep, const char* corps, size_t corps_len) {
    TeleConn c;
    memset(&c, 0, sizeof(c));
    int via_proxy_clair = 0;
    if (conn_open(&c, ep, &via_proxy_clair) != 0) return -1;
    tele_borne_recv(conn_fd(&c), tele_timeout_reponse());  /* lecture reponse bornee */

    char auth[512] = {0};
    if (via_proxy_clair) {
        ProxyInfo px;
        if (resolve_proxy(ep, &px)) proxy_auth_header(&px, auth, sizeof(auth));
    }

    SB req;
    sb_init(&req);
    int rc = -1;
    if (via_proxy_clair) {
        if (sb_printf(&req, "POST http://%s:%d%s/v1/metrics HTTP/1.1\r\n",
                      ep->host, ep->port, ep->path) != 0) goto fin;
    } else {
        if (sb_printf(&req, "POST %s/v1/metrics HTTP/1.1\r\n", ep->path) != 0) goto fin;
    }
    if (sb_printf(&req, "Host: %s:%d\r\n", ep->host, ep->port) != 0) goto fin;
    if (auth[0] && sb_puts(&req, auth) != 0) goto fin;
    if (sb_puts(&req, "Content-Type: application/json\r\n") != 0) goto fin;
    if (sb_printf(&req, "Content-Length: %zu\r\n", corps_len) != 0) goto fin;
    if (sb_puts(&req, "Connection: close\r\n\r\n") != 0) goto fin;
    if (sb_append(&req, corps, corps_len) != 0) goto fin;

    if (conn_send(&c, req.data, req.len) != 0) goto fin;

    /* Lit assez pour la ligne de statut. */
    {
        char buf[512];
        int k = conn_recv(&c, buf, sizeof(buf) - 1);
        if (k <= 0) goto fin;
        buf[k] = '\0';
        if (strncmp(buf, "HTTP/1.", 7) == 0) {
            const char* sp = strchr(buf, ' ');
            if (sp && sp[1] == '2') rc = 0;
        }
    }
fin:
    sb_free(&req);
    conn_close(&c);
    return rc;
}

/* ================================================================
 * 5. Thread exporteur + API publique.
 * ================================================================ */

/* Draine la file (sous verrou deja tenu) : transfere la propriete des
 * noms vers un tableau local alloue libc. Rend le tableau (a free) et
 * pose *n. Verrou TOUJOURS tenu a l'entree et a la sortie. */
static TeleEvent* draine_locked(size_t* n) {
    *n = g.nb;
    if (g.nb == 0) return NULL;
    TeleEvent* out = (TeleEvent*)malloc(sizeof(TeleEvent) * g.nb);
    if (!out) {
        /* OOM : on jette la fenetre pour ne pas bloquer (les noms sont libere). */
        for (size_t i = 0; i < g.nb; i++) free(g.ring[(g.tete + i) % g.cap].nom);
        g.tete = g.queue = g.nb = 0;
        *n = 0;
        return NULL;
    }
    for (size_t i = 0; i < g.nb; i++)
        out[i] = g.ring[(g.tete + i) % g.cap];
    g.tete = g.queue = g.nb = 0;
    return out;
}

static void envoie_lot(TeleEvent* ev, size_t n, uint64_t dropped_snapshot) {
    if (n == 0) return;
    Endpoint ep;
    if (parse_endpoint(g.cfg.endpoint, &ep) == 0) {
        SB corps;
        if (serialise(ev, n, dropped_snapshot, &corps) == 0) {
            if (transport_post(&ep, corps.data, corps.len) == 0) {
                hx_verrouille(&g.qmx);
                g.batches++;
                hx_deverrouille(&g.qmx);
            }
            sb_free(&corps);
        }
    }
    for (size_t i = 0; i < n; i++) free(ev[i].nom);
    free(ev);
}

#ifdef _WIN32
static DWORD WINAPI tele_thread_fn(LPVOID arg) {
#else
static void* tele_thread_fn(void* arg) {
#endif
    (void)arg;
    int intervalle = g.cfg.flush_intervalle_ms > 0 ? g.cfg.flush_intervalle_ms
                                                    : TELE_FLUSH_MS_DEFAUT;
    for (;;) {
        hx_verrouille(&g.qmx);
        while (!g.stop && g.nb == 0 && g.flush_req == g.flush_done)
            hx_cond_attend(&g.qcond, &g.qmx, intervalle);

        uint64_t req_snapshot = g.flush_req;
        uint64_t dropped_snap = g.dropped;
        size_t n = 0;
        TeleEvent* ev = draine_locked(&n);
        int doit_stop = g.stop;
        hx_deverrouille(&g.qmx);

        envoie_lot(ev, n, dropped_snap);

        hx_verrouille(&g.qmx);
        g.flush_done = req_snapshot;
        hx_cond_signale(&g.flush_cond);
        int reste = (g.nb > 0);
        hx_deverrouille(&g.qmx);

        if (doit_stop && !reste) break;
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

void owl_telemetrie_config_defaut(OwlTelemetrieConfig* cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->verify_level        = 2;   /* OWL_TLS_VERIFY_FULL */
    cfg->timeout_connexion_ms = TELE_TIMEOUT_DEFAUT_MS;
    cfg->timeout_reponse_ms   = TELE_TIMEOUT_DEFAUT_MS;
    cfg->file_capacite        = TELE_FILE_CAP_DEFAUT;
    cfg->flush_intervalle_ms  = TELE_FLUSH_MS_DEFAUT;
}

bool owl_telemetrie_init(const OwlTelemetrieConfig* cfg) {
    if (g.inited && g.thread_running) return false;  /* reconfiguration a chaud interdite */

    if (!g.inited) {
        hx_mutex_init(&g.qmx);
        hx_cond_init(&g.qcond);
        hx_cond_init(&g.flush_cond);
    }
    free(g.ring);
    memset(&g.cfg, 0, sizeof(g.cfg));
    g.cfg = *cfg;
    g.cap = g.cfg.file_capacite ? g.cfg.file_capacite : TELE_FILE_CAP_DEFAUT;
    g.ring = (TeleEvent*)calloc(g.cap, sizeof(TeleEvent));
    g.tete = g.queue = g.nb = 0;
    g.flush_req = g.flush_done = 0;
    g.stop = 0;
    g.dropped = 0;
    g.batches = 0;
    g.inited = 1;

    if (!g.ring) return false;

    /* Pre-init TLS sur le thread PRINCIPAL : l'init paresseuse de
     * g_cacert/g_drbg (net_tcp_tls) n'est pas verrouillee. */
    owl_tcp_global_init();
    if (g.cfg.actif && g.cfg.endpoint[0] &&
        strncmp(g.cfg.endpoint, "https://", 8) == 0) {
        if (!owl_tls_global_init()) return false;
    }
    return true;
}

bool owl_telemetrie_start(void) {
    if (!g.inited) return false;
    if (!g.cfg.actif) return true;        /* inactive : AUCUN thread */
    if (g.thread_running) return true;
    g.stop = 0;
#ifdef _WIN32
    g.thread = CreateThread(NULL, 0, tele_thread_fn, NULL, 0, NULL);
    if (!g.thread) return false;
#else
    if (pthread_create(&g.thread, NULL, tele_thread_fn, NULL) != 0) return false;
#endif
    g.thread_running = 1;
    return true;
}

void owl_telemetrie_push_event(const char* traitement_nom, uint64_t duree_us,
                               uint64_t timestamp_unix_ns) {
    if (!g.inited || !g.cfg.actif) return;
    char* copie = strdup(traitement_nom ? traitement_nom : "");
    if (!copie) return;

    hx_verrouille(&g.qmx);
    if (g.stop) {
        /* Arret en cours : on n'accepte plus. */
        hx_deverrouille(&g.qmx);
        free(copie);
        return;
    }
    if (g.nb >= g.cap) {
        /* File pleine -> drop-new : l'evenement entrant est rejete, les
         * evenements deja acceptes sont preserves et livres ; le compteur
         * de pertes (exporte en metrique) rend la perte observable. */
        g.dropped++;
        hx_deverrouille(&g.qmx);
        free(copie);
        return;
    }
    g.ring[g.queue].nom      = copie;
    g.ring[g.queue].duree_us = duree_us;
    g.ring[g.queue].ts_ns    = timestamp_unix_ns;
    g.queue = (g.queue + 1) % g.cap;
    g.nb++;
    /* Pas de reveil du thread ici : le drain est pilote par l'intervalle
     * de flush (batching), par flush() explicite ou par l'arret. Reveiller
     * a chaque evenement produirait un POST par evenement (lots d'un seul
     * point) au lieu d'un lot agrege. push reste donc le plus leger
     * possible cote VM : une copie sous verrou, rien d'autre. */
    hx_deverrouille(&g.qmx);
}

void owl_telemetrie_identifie(const char* user_id) {
    if (!g.inited) return;   /* la couche d'activation stocke et réapplique à l'init */
    hx_verrouille(&g.qmx);
    const char* src = user_id ? user_id : "";
    snprintf(g.cfg.user_id, sizeof(g.cfg.user_id), "%s", src);
    hx_deverrouille(&g.qmx);
}

void owl_telemetrie_flush(void) {
    if (!g.inited || !g.cfg.actif) return;

    if (!g.thread_running) {
        /* Pas de thread : drain + envoi directement sur l'appelant. */
        hx_verrouille(&g.qmx);
        uint64_t dropped_snap = g.dropped;
        size_t n = 0;
        TeleEvent* ev = draine_locked(&n);
        hx_deverrouille(&g.qmx);
        envoie_lot(ev, n, dropped_snap);
        return;
    }

    hx_verrouille(&g.qmx);
    uint64_t cible = ++g.flush_req;
    hx_cond_signale(&g.qcond);
    /* Les recv du thread sont deja bornes (SO_RCVTIMEO) : un lot vers un
     * pair muet avorte en ~timeout_reponse et flush_done avance. La
     * deadline ci-dessous est une defense en profondeur : meme si le
     * thread restait coince hors de ces recv, flush() ne gele JAMAIS le
     * thread principal (contrat « appelable depuis le thread principal »).
     * Budget = un cycle de transport complet (connexion + reponse) + marge. */
    uint64_t deadline = hx_now_ms()
        + (uint64_t)tele_timeout_connexion() + (uint64_t)tele_timeout_reponse()
        + 4000ULL;
    while (g.flush_done < cible) {
        uint64_t maintenant = hx_now_ms();
        if (maintenant >= deadline) break;
        hx_cond_attend(&g.flush_cond, &g.qmx, (int)(deadline - maintenant));
    }
    hx_deverrouille(&g.qmx);
}

void owl_telemetrie_stop(void) {
    if (!g.inited || !g.thread_running) return;
    hx_verrouille(&g.qmx);
    g.stop = 1;
    hx_cond_signale(&g.qcond);
    hx_deverrouille(&g.qmx);
#ifdef _WIN32
    WaitForSingleObject(g.thread, INFINITE);
    CloseHandle(g.thread);
#else
    pthread_join(g.thread, NULL);
#endif
    g.thread_running = 0;
}

void owl_telemetrie_shutdown(void) {
    if (!g.inited) return;
    owl_telemetrie_stop();
    /* Libere ce qui restait en file (jamais envoye). */
    for (size_t i = 0; i < g.nb; i++) free(g.ring[(g.tete + i) % g.cap].nom);
    free(g.ring);
    g.ring = NULL;
    g.nb = g.tete = g.queue = g.cap = 0;
    hx_cond_detruit(&g.flush_cond);
    hx_cond_detruit(&g.qcond);
    hx_mutex_detruit(&g.qmx);
    g.inited = 0;
}

uint64_t owl_telemetrie_dropped_count(void) { return g.dropped; }
uint64_t owl_telemetrie_batches_envoyes(void) { return g.batches; }
int      owl_telemetrie_thread_actif(void) { return g.thread_running; }
