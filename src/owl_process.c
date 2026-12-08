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

/* Bloc d'environnement en overlay (parent + cles fournies). NULL si envCount==0
 * (CreateProcess herite alors tel quel). Le resultat doit etre libere par free. */
static char* build_env_block(const OwlProcSpec* spec) {
    if (spec->envCount <= 0) return NULL;

    ByteBuf b; bb_init(&b);
    char* parent = GetEnvironmentStringsA();
    if (parent) {
        const char* p = parent;
        while (*p) {
            size_t entryLen = strlen(p);
            /* nom = avant le premier '='. Les entrees Windows "=C:=..." (nom
             * commencant par '=') ne matchent aucune cle overlay : conservees. */
            const char* eq = memchr(p, '=', entryLen);
            size_t nameLen = eq ? (size_t)(eq - p) : entryLen;
            int overridden = 0;
            for (int i = 0; i < spec->envCount && !overridden; i++) {
                const char* k = spec->envKeys[i];
                if (ci_equal(p, nameLen, k, strlen(k))) overridden = 1;
            }
            if (!overridden) {
                bb_append(&b, p, entryLen);
                bb_push(&b, '\0');
            }
            p += entryLen + 1;
        }
        FreeEnvironmentStringsA(parent);
    }
    for (int i = 0; i < spec->envCount; i++) {
        const char* k = spec->envKeys[i];
        const char* v = spec->envVals[i] ? spec->envVals[i] : "";
        bb_append(&b, k, strlen(k));
        bb_push(&b, '=');
        bb_append(&b, v, strlen(v));
        bb_push(&b, '\0');
    }
    bb_push(&b, '\0');  /* terminateur du bloc */
    return b.data;      /* peut etre NULL si tout vide + OOM ; gere par caller */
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
    return CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                       OPEN_EXISTING, 0, NULL);
}

int owl_process_run(const OwlProcSpec* spec, OwlProcResult* res) {
    memset(res, 0, sizeof(*res));

    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;

    HANDLE outRd = NULL, outWr = NULL;   /* stdout pipe */
    HANDLE errRd = NULL, errWr = NULL;   /* stderr pipe */
    HANDLE inRd  = NULL, inWr  = NULL;   /* stdin pipe */
    HANDLE nullOut = NULL, nullErr = NULL, nullIn = NULL;
    int rc = -1;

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

    /* --- ligne de commande --- */
    ByteBuf cmd; bb_init(&cmd);
    append_quoted(&cmd, spec->program);
    for (int i = 0; i < spec->argc; i++) {
        bb_push(&cmd, ' ');
        append_quoted(&cmd, spec->argv[i]);
    }
    bb_push(&cmd, '\0');
    if (!cmd.data) goto cleanup;

    char* envBlock = build_env_block(spec);

    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput  = childIn;
    si.hStdOutput = childOut;
    si.hStdError  = childErr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    BOOL ok = CreateProcessA(
        spec->program,       /* lpApplicationName : exe exact */
        cmd.data,            /* lpCommandLine (argv[0] = program par convention) */
        NULL, NULL,
        TRUE,                /* heritage des handles */
        0,
        envBlock,            /* NULL = herite */
        spec->cwd,           /* NULL = herite */
        &si, &pi);

    free(cmd.data);
    free(envBlock);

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

int owl_process_run(const OwlProcSpec* spec, OwlProcResult* res) {
    memset(res, 0, sizeof(*res));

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
