// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/* owl_process.c — lancement synchrone d'un processus externe (cf owl_process.h).
 *
 * Deux implementations OS, aucune dependance nouvelle, binaire statique
 * preserve. Ce fichier n'inclut aucun header interne OWL : il peut donc tirer
 * <windows.h> sans collisionner avec le TokenType du scanner (meme precaution
 * que owl_parallel.c). */

#ifdef _WIN32
  #ifndef _WIN32_WINNT
    #define _WIN32_WINNT 0x0600
  #endif
#endif

#include "owl_process.h"

#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------
 * Buffer d'octets croissant (partage Win/Unix).
 * ---------------------------------------------------------------- */
typedef struct {
    char*  data;
    size_t len;
    size_t cap;
} ByteBuf;

static void bb_init(ByteBuf* b) { b->data = NULL; b->len = 0; b->cap = 0; }

static int bb_reserve(ByteBuf* b, size_t extra) {
    if (b->len + extra <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < b->len + extra) ncap *= 2;
    char* nd = (char*)realloc(b->data, ncap);
    if (!nd) return -1;
    b->data = nd;
    b->cap = ncap;
    return 0;
}

static int bb_append(ByteBuf* b, const char* src, size_t n) {
    if (n == 0) return 0;
    if (bb_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int bb_push(ByteBuf* b, char c) { return bb_append(b, &c, 1); }

/* ================================================================
 * WINDOWS
 * ================================================================ */
#ifdef _WIN32

#include <windows.h>
#include <wchar.h>

/* OWL manipule de l'UTF-8 : tout passage a l'API Win32 doit transiter par
 * l'UTF-16 (API *W). Le backend ANSI (CreateProcessA, GetEnvironmentStringsA,
 * CreateFileA) relisait les octets UTF-8 en code page locale -> mojibake sur
 * chemin/cwd/env accentues, et lancement introuvable. */

static int ci_equal(const char* a, size_t alen, const char* b, size_t blen) {
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 32);
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 32);
        if (ca != cb) return 0;
    }
    return 1;
}

/* Compare insensible a la casse sur la plage ASCII, en wide (noms de variables
 * d'environnement : ASCII par convention). */
static int ci_equal_w(const wchar_t* a, size_t alen, const wchar_t* b, size_t blen) {
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; i++) {
        wchar_t ca = a[i], cb = b[i];
        if (ca >= L'a' && ca <= L'z') ca = (wchar_t)(ca - 32);
        if (cb >= L'a' && cb <= L'z') cb = (wchar_t)(cb - 32);
        if (ca != cb) return 0;
    }
    return 1;
}

/* UTF-8 -> UTF-16 fraichement alloue (free a la charge du caller). NULL si
 * entree NULL ou conversion impossible. */
static wchar_t* utf8_to_wide(const char* s) {
    if (!s) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t* w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) { free(w); return NULL; }
    return w;
}

/* Buffer wide croissant (construction du bloc d'environnement, qui contient des
 * NUL integres et ne peut donc pas se traiter comme une C-string unique). */
typedef struct {
    wchar_t* data;
    size_t   len;
    size_t   cap;
} WideBuf;

static void wb_init(WideBuf* b) { b->data = NULL; b->len = 0; b->cap = 0; }

static int wb_reserve(WideBuf* b, size_t extra) {
    if (b->len + extra <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap * 2 : 256;
    while (ncap < b->len + extra) ncap *= 2;
    wchar_t* nd = (wchar_t*)realloc(b->data, ncap * sizeof(wchar_t));
    if (!nd) return -1;
    b->data = nd;
    b->cap = ncap;
    return 0;
}

static int wb_append(WideBuf* b, const wchar_t* src, size_t n) {
    if (n == 0) return 0;
    if (wb_reserve(b, n) != 0) return -1;
    memcpy(b->data + b->len, src, n * sizeof(wchar_t));
    b->len += n;
    return 0;
}

static int wb_push(WideBuf* b, wchar_t c) { return wb_append(b, &c, 1); }

/* Le programme designe-t-il un chemin (vs un simple nom a resoudre via PATH) ?
 * Presence d'un separateur de chemin ou d'une lettre de lecteur "X:". */
static int program_is_path(const char* p) {
    if (!p || !p[0]) return 0;
    for (const char* c = p; *c; c++) {
        if (*c == '/' || *c == '\\') return 1;
    }
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':') return 1;
    return 0;
}

/* Quote d'un argument pour CommandLineToArgvW (regles MSVCRT). */
static void append_quoted(ByteBuf* b, const char* arg) {
    size_t len = strlen(arg);
    int needQuote = (len == 0);
    for (size_t i = 0; i < len && !needQuote; i++) {
        char c = arg[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '"') needQuote = 1;
    }
    if (!needQuote) { bb_append(b, arg, len); return; }
    bb_push(b, '"');
    size_t i = 0;
    while (i < len) {
        size_t nbs = 0;
        while (i < len && arg[i] == '\\') { nbs++; i++; }
        if (i == len) {
            for (size_t k = 0; k < nbs * 2; k++) bb_push(b, '\\');
            break;
        } else if (arg[i] == '"') {
            for (size_t k = 0; k < nbs * 2 + 1; k++) bb_push(b, '\\');
            bb_push(b, '"');
            i++;
        } else {
            for (size_t k = 0; k < nbs; k++) bb_push(b, '\\');
            bb_push(b, arg[i]);
            i++;
        }
    }
    bb_push(b, '"');
}

/* Bloc d'environnement wide en overlay (parent + cles fournies). NULL si
 * envCount==0 (CreateProcess herite alors tel quel). Le bloc wide impose
 * CREATE_UNICODE_ENVIRONMENT cote CreateProcessW. Resultat libere par free. */
static wchar_t* build_env_block_w(const OwlProcSpec* spec) {
    if (spec->envCount <= 0) return NULL;

    /* Cles/valeurs overlay converties une fois en UTF-16. */
    wchar_t** keysW = (wchar_t**)calloc((size_t)spec->envCount, sizeof(wchar_t*));
    wchar_t** valsW = (wchar_t**)calloc((size_t)spec->envCount, sizeof(wchar_t*));
    if (!keysW || !valsW) { free(keysW); free(valsW); return NULL; }
    for (int i = 0; i < spec->envCount; i++) {
        keysW[i] = utf8_to_wide(spec->envKeys[i]);
        valsW[i] = utf8_to_wide(spec->envVals[i] ? spec->envVals[i] : "");
    }

    WideBuf b; wb_init(&b);
    wchar_t* parent = GetEnvironmentStringsW();
    if (parent) {
        const wchar_t* p = parent;
        while (*p) {
            size_t entryLen = wcslen(p);
            /* nom = avant le premier '='. Les entrees Windows "=C:=..." (nom
             * commencant par '=') ne matchent aucune cle overlay : conservees. */
            const wchar_t* eq = wmemchr(p, L'=', entryLen);
            size_t nameLen = eq ? (size_t)(eq - p) : entryLen;
            int overridden = 0;
            for (int i = 0; i < spec->envCount && !overridden; i++) {
                if (keysW[i] && ci_equal_w(p, nameLen, keysW[i], wcslen(keysW[i]))) overridden = 1;
            }
            if (!overridden) {
                wb_append(&b, p, entryLen);
                wb_push(&b, L'\0');
            }
            p += entryLen + 1;
        }
        FreeEnvironmentStringsW(parent);
    }
    for (int i = 0; i < spec->envCount; i++) {
        if (!keysW[i]) continue;
        wb_append(&b, keysW[i], wcslen(keysW[i]));
        wb_push(&b, L'=');
        if (valsW[i]) wb_append(&b, valsW[i], wcslen(valsW[i]));
        wb_push(&b, L'\0');
    }
    wb_push(&b, L'\0');  /* double NUL terminateur du bloc */

    for (int i = 0; i < spec->envCount; i++) { free(keysW[i]); free(valsW[i]); }
    free(keysW); free(valsW);
    return b.data;       /* peut etre NULL si tout vide + OOM ; gere par caller */
}

/* Resout le programme en chemin absolu wide.
 *   - chemin explicite (sep ou lettre de lecteur) : converti tel quel, pas de
 *     recherche PATH (CreateProcessW echouera proprement s'il n'existe pas).
 *   - nom seul : SearchPathW avec le PATH EFFECTIF = valeur PATH de l'overlay
 *     si fournie, sinon le PATH du parent (lpPath NULL). Extension par defaut
 *     ".exe" pour les noms sans extension. Symetrie avec execvp cote Unix, ou
 *     l'overlay env est applique avant l'exec dans l'enfant.
 * Retour : wchar_t* alloue (free par caller), NULL si introuvable. */
static wchar_t* resolve_program_w(const OwlProcSpec* spec) {
    const char* prog = spec->program;
    if (program_is_path(prog)) return utf8_to_wide(prog);

    wchar_t* fileW = utf8_to_wide(prog);
    if (!fileW) return NULL;

    const char* pathOverlay = NULL;
    for (int i = 0; i < spec->envCount; i++) {
        const char* k = spec->envKeys[i];
        if (ci_equal(k, strlen(k), "PATH", 4)) { pathOverlay = spec->envVals[i]; break; }
    }
    wchar_t* pathW = pathOverlay ? utf8_to_wide(pathOverlay) : NULL;

    wchar_t* resolved = NULL;
    DWORD need = SearchPathW(pathW, fileW, L".exe", 0, NULL, NULL);
    if (need > 0) {
        resolved = (wchar_t*)malloc((size_t)need * sizeof(wchar_t));
        if (resolved) {
            DWORD got = SearchPathW(pathW, fileW, L".exe", need, resolved, NULL);
            if (got == 0) { free(resolved); resolved = NULL; }
        }
    }
    free(fileW);
    free(pathW);
    return resolved;
}

typedef struct {
    HANDLE   pipe;
    ByteBuf  buf;
} DrainCtx;

static DWORD WINAPI drain_thread(LPVOID arg) {
    DrainCtx* ctx = (DrainCtx*)arg;
    char tmp[4096];
    DWORD got = 0;
    while (ReadFile(ctx->pipe, tmp, sizeof(tmp), &got, NULL) && got > 0) {
        bb_append(&ctx->buf, tmp, (size_t)got);
    }
    return 0;
}

/* Ouvre un handle vers NUL, heritable. */
static HANDLE open_null_handle(void) {
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    return CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                       OPEN_EXISTING, 0, NULL);
}

/* Lancement detache (fire-and-forget) : DETACHED_PROCESS, stdio -> NUL, aucun
 * pipe, aucune attente. Rend 0 si CreateProcessW a abouti (res->pid =
 * dwProcessId), -1 sinon. Les handles du process sont fermes aussitot : l'enfant
 * survit au host. */
static int run_detached_win(const OwlProcSpec* spec, OwlProcResult* res) {
    wchar_t* appW      = resolve_program_w(spec);
    wchar_t* cmdW      = NULL;
    wchar_t* envBlockW = NULL;
    wchar_t* cwdW      = NULL;
    HANDLE   nullH     = INVALID_HANDLE_VALUE;
    int      rc        = -1;

    if (!appW) goto done;

    ByteBuf cmd; bb_init(&cmd);
    append_quoted(&cmd, spec->program);
    for (int i = 0; i < spec->argc; i++) {
        bb_push(&cmd, ' ');
        append_quoted(&cmd, spec->argv[i]);
    }
    bb_push(&cmd, '\0');
    if (!cmd.data) goto done;
    cmdW = utf8_to_wide(cmd.data);
    free(cmd.data);
    if (!cmdW) goto done;

    envBlockW = build_env_block_w(spec);
    cwdW = utf8_to_wide(spec->cwd);

    nullH = open_null_handle();   /* heritable : partage stdin/stdout/stderr */

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput  = nullH;
    si.hStdOutput = nullH;
    si.hStdError  = nullH;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    DWORD creationFlags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP
                        | (envBlockW ? CREATE_UNICODE_ENVIRONMENT : 0);
    BOOL ok = CreateProcessW(appW, cmdW, NULL, NULL,
                             TRUE, creationFlags, envBlockW, cwdW, &si, &pi);
    if (ok) {
        res->launched = 1;
        res->pid = (long)pi.dwProcessId;
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        rc = 0;
    }

done:
    if (nullH != INVALID_HANDLE_VALUE && nullH != NULL) CloseHandle(nullH);
    free(appW);
    free(cmdW);
    free(envBlockW);
    free(cwdW);
    return rc;
}

int owl_process_run(const OwlProcSpec* spec, OwlProcResult* res) {
    memset(res, 0, sizeof(*res));

    if (spec->detached) return run_detached_win(spec, res);

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE outRd = NULL, outWr = NULL;   /* stdout pipe */
    HANDLE errRd = NULL, errWr = NULL;   /* stderr pipe */
    HANDLE inRd  = NULL, inWr  = NULL;   /* stdin pipe */
    HANDLE nullOut = NULL, nullErr = NULL, nullIn = NULL;
    int rc = -1;

    /* Surfaces chaine portees en UTF-16 (liberees au cleanup). */
    wchar_t* cmdW      = NULL;   /* ligne de commande */
    wchar_t* appW      = NULL;   /* lpApplicationName resolu */
    wchar_t* envBlockW = NULL;   /* bloc d'environnement overlay */
    wchar_t* cwdW      = NULL;   /* dossier de travail */

    /* --- stdout --- */
    HANDLE childOut;
    if (spec->stdoutMode == OWL_PROC_STREAM_CAPTURE) {
        if (!CreatePipe(&outRd, &outWr, &sa, 0)) goto cleanup;
        SetHandleInformation(outRd, HANDLE_FLAG_INHERIT, 0);
        childOut = outWr;
    } else if (spec->stdoutMode == OWL_PROC_STREAM_IGNORE) {
        nullOut = open_null_handle();
        childOut = nullOut;
    } else { /* CONSOLE */
        childOut = GetStdHandle(STD_OUTPUT_HANDLE);
    }

    /* --- stderr --- */
    HANDLE childErr;
    if (spec->stderrMode == OWL_PROC_STREAM_MERGE) {
        childErr = childOut;   /* stderr -> meme destination que stdout */
    } else if (spec->stderrMode == OWL_PROC_STREAM_CAPTURE) {
        if (!CreatePipe(&errRd, &errWr, &sa, 0)) goto cleanup;
        SetHandleInformation(errRd, HANDLE_FLAG_INHERIT, 0);
        childErr = errWr;
    } else if (spec->stderrMode == OWL_PROC_STREAM_IGNORE) {
        nullErr = open_null_handle();
        childErr = nullErr;
    } else { /* CONSOLE */
        childErr = GetStdHandle(STD_ERROR_HANDLE);
    }

    /* --- stdin --- */
    HANDLE childIn;
    int hasStdin = (spec->stdinData != NULL && spec->stdinLen > 0);
    if (hasStdin) {
        if (!CreatePipe(&inRd, &inWr, &sa, 0)) goto cleanup;
        SetHandleInformation(inWr, HANDLE_FLAG_INHERIT, 0);
        childIn = inRd;
    } else {
        /* Pas d'entree : NUL -> toute lecture enfant renvoie EOF immediatement. */
        nullIn = open_null_handle();
        childIn = nullIn;
    }

    /* --- resolution du programme (chemin direct ou recherche PATH) --- */
    appW = resolve_program_w(spec);
    if (!appW) {
        /* Programme introuvable (nom absent du PATH effectif) : echec propre. */
        goto cleanup;
    }

    /* --- ligne de commande (construite en UTF-8 puis convertie en UTF-16) --- */
    ByteBuf cmd; bb_init(&cmd);
    append_quoted(&cmd, spec->program);
    for (int i = 0; i < spec->argc; i++) {
        bb_push(&cmd, ' ');
        append_quoted(&cmd, spec->argv[i]);
    }
    bb_push(&cmd, '\0');
    if (!cmd.data) goto cleanup;
    cmdW = utf8_to_wide(cmd.data);   /* CreateProcessW exige un buffer modifiable */
    free(cmd.data);
    if (!cmdW) goto cleanup;

    envBlockW = build_env_block_w(spec);
    cwdW = utf8_to_wide(spec->cwd);  /* NULL si spec->cwd NULL -> herite */

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput  = childIn;
    si.hStdOutput = childOut;
    si.hStdError  = childErr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    DWORD creationFlags = envBlockW ? CREATE_UNICODE_ENVIRONMENT : 0;
    BOOL ok = CreateProcessW(
        appW,                /* lpApplicationName : exe resolu */
        cmdW,                /* lpCommandLine (argv[0] = program par convention) */
        NULL, NULL,
        TRUE,                /* heritage des handles */
        creationFlags,       /* CREATE_UNICODE_ENVIRONMENT si bloc env wide */
        envBlockW,           /* NULL = herite */
        cwdW,                /* NULL = herite */
        &si, &pi);

    if (!ok) {
        /* Programme introuvable / lancement impossible : echec propre. */
        goto cleanup;
    }

    res->launched = 1;
    res->pid = (long)pi.dwProcessId;

    /* Les extremites ecriture cote enfant ne servent plus au parent : les
     * fermer est indispensable pour que les drains voient l'EOF. */
    if (outWr) { CloseHandle(outWr); outWr = NULL; }
    if (errWr) { CloseHandle(errWr); errWr = NULL; }
    if (inRd)  { CloseHandle(inRd);  inRd  = NULL; }

    /* Drains concurrents (evitent le deadlock pipe-plein). */
    DrainCtx outCtx, errCtx;
    outCtx.pipe = outRd; bb_init(&outCtx.buf);
    errCtx.pipe = errRd; bb_init(&errCtx.buf);
    HANDLE tOut = NULL, tErr = NULL;
    if (outRd) tOut = CreateThread(NULL, 0, drain_thread, &outCtx, 0, NULL);
    if (errRd) tErr = CreateThread(NULL, 0, drain_thread, &errCtx, 0, NULL);

    /* Ecriture de l'entree standard puis fermeture. */
    if (hasStdin && inWr) {
        size_t off = 0;
        while (off < spec->stdinLen) {
            DWORD written = 0;
            DWORD chunk = (DWORD)((spec->stdinLen - off > 0x10000) ? 0x10000 : (spec->stdinLen - off));
            if (!WriteFile(inWr, spec->stdinData + off, chunk, &written, NULL) || written == 0) break;
            off += written;
        }
        CloseHandle(inWr); inWr = NULL;
    }

    /* Attente avec timeout. */
    DWORD waitMs = (spec->timeoutMs > 0) ? (DWORD)spec->timeoutMs : INFINITE;
    DWORD wr = WaitForSingleObject(pi.hProcess, waitMs);
    if (wr == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, INFINITE);
        res->timedOut = 1;
    }

    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    res->exitCode = (int)code;

    /* Fin des drains (les threads sortent sur EOF des pipes). */
    if (tOut) { WaitForSingleObject(tOut, INFINITE); CloseHandle(tOut); }
    if (tErr) { WaitForSingleObject(tErr, INFINITE); CloseHandle(tErr); }

    res->out = outCtx.buf.data; res->outLen = outCtx.buf.len;
    res->err = errCtx.buf.data; res->errLen = errCtx.buf.len;

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    rc = 0;

cleanup:
    if (outRd) CloseHandle(outRd);
    if (outWr) CloseHandle(outWr);
    if (errRd) CloseHandle(errRd);
    if (errWr) CloseHandle(errWr);
    if (inRd)  CloseHandle(inRd);
    if (inWr)  CloseHandle(inWr);
    if (nullOut) CloseHandle(nullOut);
    if (nullErr) CloseHandle(nullErr);
    if (nullIn)  CloseHandle(nullIn);
    free(cmdW);
    free(appW);
    free(envBlockW);
    free(cwdW);
    return rc;
}

#else  /* ================= UNIX ================= */

#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <sys/wait.h>
#include <sys/types.h>
#include <time.h>

extern char** environ;

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void set_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

/* Lancement detache (fire-and-forget) : double-fork + setsid pour reparenter le
 * vrai process (petit-fils) a init, zero zombie cote host (l'intermediaire est
 * reape ici). Le PID du petit-fils remonte par un pipe ; un second pipe CLOEXEC
 * signale un echec d'execvp (errno). Rend 0 si le spawn a abouti (res->pid =
 * petit-fils), -1 sinon. stdio de l'enfant -> /dev/null. */
static int run_detached_posix(const OwlProcSpec* spec, OwlProcResult* res) {
    int pidPipe[2] = {-1,-1};   /* petit-fils -> parent : son PID */
    int errRep[2]  = {-1,-1};   /* petit-fils -> parent : errno d'execvp (CLOEXEC) */

    if (pipe(pidPipe) != 0) return -1;
    if (pipe(errRep) != 0) {
        close(pidPipe[0]); close(pidPipe[1]);
        return -1;
    }
    fcntl(errRep[1], F_SETFD, FD_CLOEXEC);

    pid_t mid = fork();
    if (mid < 0) {
        close(pidPipe[0]); close(pidPipe[1]);
        close(errRep[0]);  close(errRep[1]);
        return -1;
    }

    if (mid == 0) {
        /* ---- intermediaire ---- */
        close(pidPipe[0]);
        close(errRep[0]);
        setsid();   /* nouvelle session : detache du terminal de controle */

        pid_t gc = fork();
        if (gc < 0) {
            pid_t none = -1;
            (void)!write(pidPipe[1], &none, sizeof(none));
            _exit(127);
        }
        if (gc == 0) {
            /* ---- petit-fils : le vrai process detache ---- */
            close(pidPipe[1]);   /* pas de PID a ecrire depuis le petit-fils */
            if (spec->cwd && spec->cwd[0]) {
                if (chdir(spec->cwd) != 0) {
                    int e = errno; (void)!write(errRep[1], &e, sizeof(e)); _exit(127);
                }
            }
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) close(devnull);
            }
            for (int i = 0; i < spec->envCount; i++) {
                setenv(spec->envKeys[i], spec->envVals[i] ? spec->envVals[i] : "", 1);
            }
            char** av = (char**)malloc((size_t)(spec->argc + 2) * sizeof(char*));
            if (!av) { int e = ENOMEM; (void)!write(errRep[1], &e, sizeof(e)); _exit(127); }
            av[0] = (char*)spec->program;
            for (int i = 0; i < spec->argc; i++) av[i + 1] = (char*)spec->argv[i];
            av[spec->argc + 1] = NULL;
            execvp(spec->program, av);
            { int e = errno; (void)!write(errRep[1], &e, sizeof(e)); }
            _exit(127);
        }

        /* intermediaire : transmet le PID du petit-fils puis sort (reape ici). */
        (void)!write(pidPipe[1], &gc, sizeof(gc));
        _exit(0);
    }

    /* ---- parent ---- */
    close(pidPipe[1]); pidPipe[1] = -1;
    close(errRep[1]);  errRep[1]  = -1;

    int st; waitpid(mid, &st, 0);   /* reape l'intermediaire : zero zombie */

    pid_t gcPid = 0;
    ssize_t rp = read(pidPipe[0], &gcPid, sizeof(gcPid));
    close(pidPipe[0]); pidPipe[0] = -1;

    /* read bloquant jusqu'a l'exec du petit-fils : CLOEXEC ferme errRep[1] au
     * succes (EOF, r==0) ; en cas d'echec execvp, errno y est ecrit (r>0). */
    int childErrno = 0;
    ssize_t re = read(errRep[0], &childErrno, sizeof(childErrno));
    close(errRep[0]); errRep[0] = -1;

    if (rp != (ssize_t)sizeof(gcPid) || gcPid <= 0 || re == (ssize_t)sizeof(childErrno)) {
        res->launched = 0;
        return -1;
    }

    res->launched = 1;
    res->pid = (long)gcPid;
    res->exitCode = 0;
    res->timedOut = 0;
    return 0;
}

int owl_process_run(const OwlProcSpec* spec, OwlProcResult* res) {
    memset(res, 0, sizeof(*res));

    if (spec->detached) return run_detached_posix(spec, res);

    int outP[2] = {-1,-1}, errP[2] = {-1,-1}, inP[2] = {-1,-1};
    int errReport[2] = {-1,-1};   /* pipe CLOEXEC : errno d'execvp */
    int hasStdin = (spec->stdinData != NULL && spec->stdinLen > 0);

    if (spec->stdoutMode == OWL_PROC_STREAM_CAPTURE && pipe(outP) != 0) return -1;
    if (spec->stderrMode == OWL_PROC_STREAM_CAPTURE && pipe(errP) != 0) goto fail_pre;
    if (hasStdin && pipe(inP) != 0) goto fail_pre;
    if (pipe(errReport) != 0) goto fail_pre;
    fcntl(errReport[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) goto fail_pre;

    if (pid == 0) {
        /* ---- enfant ---- */
        if (spec->cwd && spec->cwd[0]) {
            if (chdir(spec->cwd) != 0) { int e = errno; (void)!write(errReport[1], &e, sizeof(e)); _exit(127); }
        }
        /* stdout */
        if (spec->stdoutMode == OWL_PROC_STREAM_CAPTURE) { dup2(outP[1], STDOUT_FILENO); }
        else if (spec->stdoutMode == OWL_PROC_STREAM_IGNORE) {
            int n = open("/dev/null", O_WRONLY); if (n >= 0) { dup2(n, STDOUT_FILENO); close(n); }
        }
        /* stderr */
        if (spec->stderrMode == OWL_PROC_STREAM_MERGE) { dup2(STDOUT_FILENO, STDERR_FILENO); }
        else if (spec->stderrMode == OWL_PROC_STREAM_CAPTURE) { dup2(errP[1], STDERR_FILENO); }
        else if (spec->stderrMode == OWL_PROC_STREAM_IGNORE) {
            int n = open("/dev/null", O_WRONLY); if (n >= 0) { dup2(n, STDERR_FILENO); close(n); }
        }
        /* stdin */
        if (hasStdin) { dup2(inP[0], STDIN_FILENO); }
        else {
            int n = open("/dev/null", O_RDONLY); if (n >= 0) { dup2(n, STDIN_FILENO); close(n); }
        }
        /* fermer tous les fd de pipe herites restants */
        if (outP[0] >= 0) close(outP[0]); if (outP[1] >= 0) close(outP[1]);
        if (errP[0] >= 0) close(errP[0]); if (errP[1] >= 0) close(errP[1]);
        if (inP[0]  >= 0) close(inP[0]);  if (inP[1]  >= 0) close(inP[1]);
        if (errReport[0] >= 0) close(errReport[0]);

        /* overlay d'environnement */
        for (int i = 0; i < spec->envCount; i++) {
            setenv(spec->envKeys[i], spec->envVals[i] ? spec->envVals[i] : "", 1);
        }

        /* argv complet : [program, argv..., NULL] */
        char** av = (char**)malloc((size_t)(spec->argc + 2) * sizeof(char*));
        if (!av) { int e = ENOMEM; (void)!write(errReport[1], &e, sizeof(e)); _exit(127); }
        av[0] = (char*)spec->program;
        for (int i = 0; i < spec->argc; i++) av[i + 1] = (char*)spec->argv[i];
        av[spec->argc + 1] = NULL;

        execvp(spec->program, av);
        /* execvp a echoue : rapporte errno puis sort. */
        { int e = errno; (void)!write(errReport[1], &e, sizeof(e)); }
        _exit(127);
    }

    /* ---- parent ---- */
    res->pid = (long)pid;

    close(errReport[1]); errReport[1] = -1;
    if (outP[1] >= 0) { close(outP[1]); outP[1] = -1; }
    if (errP[1] >= 0) { close(errP[1]); errP[1] = -1; }
    if (inP[0]  >= 0) { close(inP[0]);  inP[0]  = -1; }

    /* Lecture non bloquante d'un eventuel errno d'execvp. */
    {
        int childErrno = 0;
        ssize_t r = read(errReport[0], &childErrno, sizeof(childErrno));
        close(errReport[0]); errReport[0] = -1;
        if (r == (ssize_t)sizeof(childErrno)) {
            /* L'exec a echoue : on reape l'enfant et on signale l'echec. */
            int st; waitpid(pid, &st, 0);
            goto fail_post;
        }
    }

    res->launched = 1;

    ByteBuf outBuf; bb_init(&outBuf);
    ByteBuf errBuf; bb_init(&errBuf);

    if (outP[0] >= 0) set_nonblock(outP[0]);
    if (errP[0] >= 0) set_nonblock(errP[0]);
    if (hasStdin && inP[1] >= 0) set_nonblock(inP[1]);

    size_t stdinOff = 0;
    long deadline = (spec->timeoutMs > 0) ? now_ms() + spec->timeoutMs : 0;
    int reaped = 0, status = 0;
    int killedForTimeout = 0;

    while (1) {
        struct pollfd pfds[3];
        int n = 0;
        int idxOut = -1, idxErr = -1, idxIn = -1;
        if (outP[0] >= 0) { pfds[n].fd = outP[0]; pfds[n].events = POLLIN; idxOut = n; n++; }
        if (errP[0] >= 0) { pfds[n].fd = errP[0]; pfds[n].events = POLLIN; idxErr = n; n++; }
        if (hasStdin && inP[1] >= 0) { pfds[n].fd = inP[1]; pfds[n].events = POLLOUT; idxIn = n; n++; }

        int timeout = 50;
        if (deadline) {
            long rem = deadline - now_ms();
            if (rem <= 0) {
                if (!reaped && !killedForTimeout) { kill(pid, SIGKILL); killedForTimeout = 1; res->timedOut = 1; }
                timeout = 0;
            } else if (rem < timeout) {
                timeout = (int)rem;
            }
        }

        if (n > 0) {
            int pr = poll(pfds, (nfds_t)n, timeout);
            if (pr > 0) {
                if (idxOut >= 0 && (pfds[idxOut].revents & (POLLIN | POLLHUP))) {
                    char tmp[4096]; ssize_t got;
                    while ((got = read(outP[0], tmp, sizeof(tmp))) > 0) bb_append(&outBuf, tmp, (size_t)got);
                    if (got == 0) { close(outP[0]); outP[0] = -1; }
                }
                if (idxErr >= 0 && (pfds[idxErr].revents & (POLLIN | POLLHUP))) {
                    char tmp[4096]; ssize_t got;
                    while ((got = read(errP[0], tmp, sizeof(tmp))) > 0) bb_append(&errBuf, tmp, (size_t)got);
                    if (got == 0) { close(errP[0]); errP[0] = -1; }
                }
                if (idxIn >= 0 && (pfds[idxIn].revents & (POLLOUT | POLLERR | POLLHUP))) {
                    ssize_t w = write(inP[1], spec->stdinData + stdinOff, spec->stdinLen - stdinOff);
                    if (w > 0) stdinOff += (size_t)w;
                    if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) { close(inP[1]); inP[1] = -1; }
                    if (stdinOff >= spec->stdinLen) { close(inP[1]); inP[1] = -1; }
                }
            }
        } else {
            /* Plus de fd a surveiller : on attend juste la fin (ou le timeout). */
            if (timeout > 0) { struct timespec ts = { timeout/1000, (long)(timeout%1000)*1000000L }; nanosleep(&ts, NULL); }
        }

        if (!reaped) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) reaped = 1;
        }

        int pipesOpen = (outP[0] >= 0) || (errP[0] >= 0);
        if (reaped && !pipesOpen) break;
        if (reaped && killedForTimeout) break;  /* process tue : ne pas bloquer sur les pipes */
    }

    if (!reaped) { waitpid(pid, &status, 0); }

    if (WIFEXITED(status))        res->exitCode = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) res->exitCode = 128 + WTERMSIG(status);

    res->out = outBuf.data; res->outLen = outBuf.len;
    res->err = errBuf.data; res->errLen = errBuf.len;

    if (outP[0] >= 0) close(outP[0]);
    if (errP[0] >= 0) close(errP[0]);
    if (hasStdin && inP[1] >= 0) close(inP[1]);
    return 0;

fail_post:
    if (outP[0] >= 0) close(outP[0]);
    if (errP[0] >= 0) close(errP[0]);
    if (hasStdin && inP[1] >= 0) close(inP[1]);
    if (errReport[0] >= 0) close(errReport[0]);
    return -1;

fail_pre:
    if (outP[0] >= 0) close(outP[0]); if (outP[1] >= 0) close(outP[1]);
    if (errP[0] >= 0) close(errP[0]); if (errP[1] >= 0) close(errP[1]);
    if (inP[0]  >= 0) close(inP[0]);  if (inP[1]  >= 0) close(inP[1]);
    if (errReport[0] >= 0) close(errReport[0]); if (errReport[1] >= 0) close(errReport[1]);
    return -1;
}

#endif

void owl_process_result_free(OwlProcResult* res) {
    if (!res) return;
    free(res->out); res->out = NULL; res->outLen = 0;
    free(res->err); res->err = NULL; res->errLen = 0;
}
