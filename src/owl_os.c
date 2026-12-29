// SPDX-License-Identifier: AGPL-3.0-only WITH LicenseRef-OWL-Runtime-Exception
/*
 * owl_os — implémentation de la couche-frontière OS (cf. owl_os.h, ).
 *
 * windows.h redéfinit TokenType, qui collide avec scanner.h (OWL). On ne tire
 * donc PAS windows.h : les quelques fonctions kernel32/shell32 nécessaires sont
 * déclarées à la main (__declspec(dllimport)) ; les variantes larges des API
 * fichier/CRT viennent des en-têtes standard (<wchar.h>, <direct.h>, <io.h>).
 */

/* _CRT_RAND_S doit précéder <stdlib.h> pour exposer rand_s (CSPRNG CRT Windows,
 * RtlGenRandom sous le capot) consommé par owl_fichier_temp_cree. */
#if defined(_WIN32)
  #define _CRT_RAND_S
#endif

#include "owl_os.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>

#if defined(_WIN32)
  #include <wchar.h>      /* _wfopen, _wstat64, _wremove, _wfullpath, _wgetenv */
  #include <direct.h>     /* _wmkdir, _wrmdir, _wchdir, _wgetcwd */
  #include <io.h>
  #include <share.h>      /* _wfsopen, _SH_DENY* */
  #include <dirent.h>     /* _WDIR, _wopendir, _wreaddir (MinGW) */
  #include <time.h>

  #ifndef CP_UTF8
    #define CP_UTF8 65001
  #endif

  __declspec(dllimport) unsigned long __stdcall GetFileAttributesW(const wchar_t* lpFileName);
  __declspec(dllimport) unsigned long __stdcall GetModuleFileNameW(void* hModule, wchar_t* lpFilename, unsigned long nSize);
  __declspec(dllimport) int __stdcall MultiByteToWideChar(unsigned int cp, unsigned long flags, const char* in, int inLen, wchar_t* out, int outLen);
  __declspec(dllimport) int __stdcall WideCharToMultiByte(unsigned int cp, unsigned long flags, const wchar_t* in, int inLen, char* out, int outLen, const char* def, int* usedDef);
  __declspec(dllimport) void* __stdcall ShellExecuteW(void* hwnd, const wchar_t* op, const wchar_t* file, const wchar_t* params, const wchar_t* dir, int show);

  wchar_t* owl_utf8_to_wide(const char* s) {
      int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
      if (n <= 0) return NULL;
      wchar_t* w = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
      if (w == NULL) return NULL;
      if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) { free(w); return NULL; }
      return w;
  }
  char* owl_wide_to_utf8(const wchar_t* w) {
      int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
      if (n <= 0) return NULL;
      char* s = (char*)malloc((size_t)n);
      if (s == NULL) return NULL;
      if (WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) <= 0) { free(s); return NULL; }
      return s;
  }
  static void owl_ascii_to_wmode(const char* mode, wchar_t* out, int cap) {
      int i = 0;
      for (; mode[i] != '\0' && i < cap - 1; i++) out[i] = (wchar_t)(unsigned char)mode[i];
      out[i] = L'\0';
  }

  FILE* owl_fopen(const char* path, const char* mode) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) return NULL;
      wchar_t wm[16]; owl_ascii_to_wmode(mode, wm, 16);
      FILE* f = _wfopen(wp, wm);
      free(wp);
      return f;
  }
  FILE* owl_fsopen(const char* path, const char* mode, int shflag) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) return NULL;
      wchar_t wm[16]; owl_ascii_to_wmode(mode, wm, 16);
      FILE* f = _wfsopen(wp, wm, shflag);
      free(wp);
      return f;
  }
  int owl_remove(const char* path) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) { errno = ENOENT; return -1; }
      int r = _wremove(wp); int e = errno; free(wp); errno = e; return r;
  }
  int owl_rename(const char* a, const char* b) {
      wchar_t* wa = owl_utf8_to_wide(a);
      wchar_t* wb = owl_utf8_to_wide(b);
      int r = -1;
      if (wa != NULL && wb != NULL) r = _wrename(wa, wb);
      else errno = ENOENT;
      int e = errno; free(wa); free(wb); errno = e; return r;
  }
  /* _wstat64 remplit un struct _stat64 ; on recopie les champs lus ailleurs dans
   * le struct stat du caller (layout CRT différent, pas de cast brut). */
  int owl_stat(const char* path, struct stat* out) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) { errno = ENOENT; return -1; }
      struct _stat64 ws;
      int r = _wstat64(wp, &ws);
      int e = errno; free(wp); errno = e;
      if (r != 0) return r;
      memset(out, 0, sizeof(*out));
      out->st_mode  = ws.st_mode;
      out->st_size  = (off_t)ws.st_size;
      out->st_mtime = (time_t)ws.st_mtime;
      out->st_atime = (time_t)ws.st_atime;
      out->st_ctime = (time_t)ws.st_ctime;
      out->st_nlink = (short)ws.st_nlink;
      out->st_dev   = ws.st_dev;
      return 0;
  }
  unsigned long owl_file_attributes(const char* path) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) return INVALID_FILE_ATTRIBUTES;
      unsigned long a = GetFileAttributesW(wp);
      free(wp);
      return a;
  }
  int owl_mkdir_one(const char* path) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) { errno = ENOENT; return -1; }
      int r = _wmkdir(wp); int e = errno; free(wp); errno = e; return r;
  }
  int owl_rmdir(const char* path) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) { errno = ENOENT; return -1; }
      int r = _wrmdir(wp); int e = errno; free(wp); errno = e; return r;
  }
  int owl_chdir(const char* path) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) { errno = ENOENT; return -1; }
      int r = _wchdir(wp); int e = errno; free(wp); errno = e; return r;
  }
  char* owl_getcwd(char* buf, size_t sz) {
      wchar_t wbuf[1024];
      if (_wgetcwd(wbuf, (int)(sizeof(wbuf) / sizeof(wbuf[0]))) == NULL) return NULL;
      int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, buf, (int)sz, NULL, NULL);
      if (n <= 0) return NULL;
      return buf;
  }
  /* getenv() narrow renvoie la valeur via la code page ANSI : une variable d'env
   * contenant un chemin accentué (profil « Zoé » -> %TEMP%) arrive en mojibake.
   * On lit en UTF-16 puis reconvertit en UTF-8. Buffer statique DYNAMIQUE réutilisé
   * entre appels (dispatch natif mono-thread : un seul résultat vivant à la fois,
   * recopié immédiatement par l'appelant). Un buffer fixe tronquait silencieusement
   * les valeurs > 1023 octets (PATH Windows typique). */
  const char* owl_getenv(const char* name) {
      wchar_t wname[128];
      int i = 0;
      for (; name[i] != '\0' && i < 127; i++) wname[i] = (wchar_t)(unsigned char)name[i];
      wname[i] = L'\0';
      const wchar_t* wv = _wgetenv(wname);
      if (wv == NULL) return NULL;
      int need = WideCharToMultiByte(CP_UTF8, 0, wv, -1, NULL, 0, NULL, NULL);
      if (need <= 0) return NULL;
      static char* buf = NULL;
      static int cap = 0;
      if (need > cap) {
          char* nb = (char*)realloc(buf, (size_t)need);
          if (nb == NULL) return NULL;
          buf = nb;
          cap = need;
      }
      int n = WideCharToMultiByte(CP_UTF8, 0, wv, -1, buf, cap, NULL, NULL);
      if (n <= 0) return NULL;
      return buf;
  }

  /* Listing large (_wopendir/_wreaddir) : chaque nom UTF-16 est reconverti en
   * UTF-8 avant d'être rendu à OWL. */
  struct OwlDir { _WDIR* wd; char name[1024]; };
  OwlDir* owl_opendir(const char* path) {
      wchar_t* wp = owl_utf8_to_wide(path);
      if (wp == NULL) return NULL;
      _WDIR* wd = _wopendir(wp);
      free(wp);
      if (wd == NULL) return NULL;
      OwlDir* d = (OwlDir*)malloc(sizeof(OwlDir));
      if (d == NULL) { _wclosedir(wd); return NULL; }
      d->wd = wd;
      return d;
  }
  const char* owl_readdir(OwlDir* d) {
      struct _wdirent* e = _wreaddir(d->wd);
      if (e == NULL) return NULL;
      if (WideCharToMultiByte(CP_UTF8, 0, e->d_name, -1, d->name,
                              (int)sizeof(d->name), NULL, NULL) <= 0)
          d->name[0] = '\0';
      return d->name;
  }
  void owl_closedir(OwlDir* d) {
      if (d == NULL) return;
      _wclosedir(d->wd);
      free(d);
  }

  int owl_module_path(char* buf, int size) {
      wchar_t wbuf[1024];
      unsigned long n = GetModuleFileNameW(NULL, wbuf,
                                           (unsigned long)(sizeof(wbuf) / sizeof(wbuf[0])));
      if (n == 0 || n >= sizeof(wbuf) / sizeof(wbuf[0])) return 0;
      int m = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, buf, size, NULL, NULL);
      if (m <= 0) return 0;
      return (int)strlen(buf);
  }

  /* Zéro heap, empreinte pile minimale : buffer WCHAR de MAX_PATH sur la pile
   * (260 x 2 = 520 o) au lieu des 1024 WCHAR de owl_module_path. Destiné au
   * crash-handler, où un malloc pourrait deadlocker (verrou du tas détenu par le
   * thread qui plante) et où la pile restante est étroite. */
  #ifndef OWL_STACK_MAX_PATH
    #define OWL_STACK_MAX_PATH 260
  #endif
  int owl_module_path_stack(char* out, int cap) {
      if (out == NULL || cap <= 0) return 0;
      wchar_t wbuf[OWL_STACK_MAX_PATH];
      unsigned long n = GetModuleFileNameW(NULL, wbuf,
                                           (unsigned long)(sizeof(wbuf) / sizeof(wbuf[0])));
      if (n == 0) { out[0] = '\0'; return 0; }
      /* Troncature (chemin > MAX_PATH) : GetModuleFileNameW renvoie la capacité
       * et laisse le buffer non terminé sur XP ; on force la terminaison avant de
       * convertir ce qu'on a (suffisant comme ancre de resymbolisation). */
      if (n >= sizeof(wbuf) / sizeof(wbuf[0])) wbuf[sizeof(wbuf) / sizeof(wbuf[0]) - 1] = L'\0';
      int m = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, out, cap, NULL, NULL);
      if (m <= 0) { out[0] = '\0'; return 0; }
      return (int)strlen(out);
  }

  int owl_fullpath(char* out, const char* in, size_t outSize) {
      wchar_t* win = owl_utf8_to_wide(in);
      if (win == NULL) return -1;
      wchar_t wout[1024];
      wchar_t* r = _wfullpath(wout, win, sizeof(wout) / sizeof(wout[0]));
      free(win);
      if (r == NULL) return -1;
      int m = WideCharToMultiByte(CP_UTF8, 0, wout, -1, out, (int)outSize, NULL, NULL);
      return m > 0 ? 0 : -1;
  }

  bool owl_shellexecute(const char* verb, const char* file, const char* params) {
      wchar_t* wv = verb   != NULL ? owl_utf8_to_wide(verb)   : NULL;
      wchar_t* wf = file   != NULL ? owl_utf8_to_wide(file)   : NULL;
      wchar_t* wp = params != NULL ? owl_utf8_to_wide(params) : NULL;
      bool ok = false;
      if (wf != NULL) {
          /* SW_SHOWNORMAL = 1 ; règle Win32 : valeur de retour > 32 = succès. */
          void* r = ShellExecuteW(NULL, wv, wf, wp, NULL, 1);
          ok = ((intptr_t)r > 32);
      }
      free(wv); free(wf); free(wp);
      return ok;
  }

#else  /* ── POSIX : pass-through (narrow déjà UTF-8) ───────────────────────── */

  #include <unistd.h>
  #include <dirent.h>
  #if defined(__APPLE__)
    #include <mach-o/dyld.h>  /* _NSGetExecutablePath */
  #endif

  FILE* owl_fopen(const char* path, const char* mode) { return fopen(path, mode); }       /* narrow-ok */
  FILE* owl_fsopen(const char* path, const char* mode, int shflag) {
      (void)shflag; return fopen(path, mode);                                              /* narrow-ok */
  }
  int   owl_remove(const char* path) { return remove(path); }                              /* narrow-ok */
  int   owl_rename(const char* a, const char* b) { return rename(a, b); }                  /* narrow-ok */
  int   owl_stat(const char* path, struct stat* out) { return stat(path, out); }           /* narrow-ok */
  int   owl_mkdir_one(const char* path) { return mkdir(path, 0755); }                       /* narrow-ok */
  int   owl_rmdir(const char* path) { return rmdir(path); }                                 /* narrow-ok */
  int   owl_chdir(const char* path) { return chdir(path); }                                 /* narrow-ok */
  char* owl_getcwd(char* buf, size_t sz) { return getcwd(buf, sz); }                        /* narrow-ok */
  const char* owl_getenv(const char* name) { return getenv(name); }                         /* narrow-ok */

  struct OwlDir { DIR* d; };
  OwlDir* owl_opendir(const char* path) {
      DIR* dd = opendir(path);                                                              /* narrow-ok */
      if (dd == NULL) return NULL;
      OwlDir* d = (OwlDir*)malloc(sizeof(OwlDir));
      if (d == NULL) { closedir(dd); return NULL; }                                         /* narrow-ok */
      d->d = dd;
      return d;
  }
  const char* owl_readdir(OwlDir* d) {
      struct dirent* e = readdir(d->d);                                                     /* narrow-ok */
      return e != NULL ? e->d_name : NULL;
  }
  void owl_closedir(OwlDir* d) {
      if (d == NULL) return;
      closedir(d->d);                                                                       /* narrow-ok */
      free(d);
  }

  int owl_module_path(char* buf, int size) {
  #if defined(__APPLE__)
      uint32_t bufsize = (uint32_t)size;
      if (_NSGetExecutablePath(buf, &bufsize) != 0) return 0;
      buf[size - 1] = '\0';
      return (int)strlen(buf);
  #else
      ssize_t n = readlink("/proc/self/exe", buf, (size_t)size - 1);
      if (n <= 0) return 0;
      buf[n] = '\0';
      return (int)n;
  #endif
  }

  /* POSIX : owl_module_path est déjà sans heap (readlink / _NSGetExecutablePath
   * écrivent directement dans le buffer du caller) — on y délègue. */
  int owl_module_path_stack(char* out, int cap) { return owl_module_path(out, cap); }

  int owl_fullpath(char* out, const char* in, size_t outSize) {
      /* Identité : les callers normalisent déjà via realpath hors de ce chemin,
       * qu'ils gardent sous _WIN32 (cf. ). */
      snprintf(out, outSize, "%s", in);
      return 0;
  }

  bool owl_shellexecute(const char* verb, const char* file, const char* params) {
      (void)verb; (void)file; (void)params;
      return false;  /* pas de shell générique hors Windows : le caller gère */
  }

#endif

/* ── Fichier temporaire sécurisé (, CWE-377) ─────────────────────────
 *
 * CSPRNG inliné sur la primitive OS (rand_s / RtlGenRandom Windows,
 * /dev/urandom POSIX) plutôt que via owl_random_bytes (stdlib_crypto) : owl_os
 * doit rester AUTONOME au link — owl-lsp tire owl_os mais ni stdlib_crypto ni
 * bcrypt. Même source d'entropie système, zéro dépendance ajoutée. */
#if defined(_WIN32)
  /* kernel32, déjà linké (cf. GetModuleFileNameW plus haut). CREATE_NEW refuse
   * si le fichier existe -> création atomique exclusive. */
  __declspec(dllimport) void* __stdcall CreateFileW(const wchar_t* name,
      unsigned long access, unsigned long share, void* sec,
      unsigned long disp, unsigned long flags, void* tmpl);
  __declspec(dllimport) int __stdcall CloseHandle(void* h);
#else
  #include <fcntl.h>
  #include <unistd.h>
#endif

static bool owl_temp_random_hex(char* out, size_t nbytes) {
    unsigned char raw[32];
    if (nbytes > sizeof raw) nbytes = sizeof raw;
#if defined(_WIN32)
    for (size_t i = 0; i < nbytes; ) {
        unsigned int r;
        if (rand_s(&r) != 0) return false;
        for (size_t k = 0; k < sizeof r && i < nbytes; k++, i++)
            raw[i] = (unsigned char)(r >> (k * 8));
    }
#else
    FILE* f = fopen("/dev/urandom", "rb");  /* narrow-ok */
    if (f == NULL) return false;
    size_t n = fread(raw, 1, nbytes, f);
    fclose(f);
    if (n != nbytes) return false;
#endif
    static const char hexd[] = "0123456789abcdef";
    for (size_t i = 0; i < nbytes; i++) {
        out[i * 2]     = hexd[raw[i] >> 4];
        out[i * 2 + 1] = hexd[raw[i] & 0x0F];
    }
    out[nbytes * 2] = '\0';
    return true;
}

bool owl_fichier_temp_cree(const char* prefixe, const char* ext,
                           char* out_chemin, size_t cap) {
    if (out_chemin == NULL || cap == 0) return false;
    if (prefixe == NULL) prefixe = "owl";
    if (ext == NULL) ext = "tmp";

    const char* tmpDir = owl_getenv("TEMP");
    if (tmpDir == NULL) tmpDir = owl_getenv("TMP");
    if (tmpDir == NULL) tmpDir = "/tmp";

    /* 128 bits de hasard -> 32 chars hex. Collision ou symlink pré-planté
     * pile sur ce nom = quasi impossible ; la boucle couvre le cas théorique. */
    for (int attempt = 0; attempt < 8; attempt++) {
        char hex[33];
        if (!owl_temp_random_hex(hex, 16)) { out_chemin[0] = '\0'; return false; }

        int len = snprintf(out_chemin, cap, "%s/%s_%s.%s",
                           tmpDir, prefixe, hex, ext);
        if (len < 0 || (size_t)len >= cap) { out_chemin[0] = '\0'; return false; }

#if defined(_WIN32)
        wchar_t* wp = owl_utf8_to_wide(out_chemin);
        if (wp == NULL) { out_chemin[0] = '\0'; return false; }
        /* GENERIC_WRITE 0x40000000, CREATE_NEW 1, FILE_ATTRIBUTE_NORMAL 0x80. */
        void* h = CreateFileW(wp, 0x40000000u, 0u, NULL, 1u, 0x80u, NULL);
        free(wp);
        if (h != (void*)(intptr_t)-1) { CloseHandle(h); return true; }
        /* Existe déjà : nouvelle tentative avec un autre nom. */
#else
        int fd = open(out_chemin, O_CREAT | O_EXCL | O_NOFOLLOW | O_WRONLY, 0600);
        if (fd >= 0) { close(fd); return true; }
        /* EEXIST = collision de nom -> réessaie. ELOOP (symlink pré-planté) ou
         * toute autre erreur = échec propre, on ne suit pas le lien. */
        if (errno != EEXIST) { out_chemin[0] = '\0'; return false; }
#endif
    }
    out_chemin[0] = '\0';
    return false;
}

bool owl_fichier_temp_nom(const char* dir, const char* prefixe, const char* ext,
                          char* out_chemin, size_t cap) {
    if (out_chemin == NULL || cap == 0) return false;
    if (prefixe == NULL) prefixe = "owl";
    if (ext == NULL) ext = "tmp";

    if (dir == NULL || *dir == '\0') {
        dir = owl_getenv("TEMP");
        if (dir == NULL) dir = owl_getenv("TMP");
        if (dir == NULL) dir = owl_getenv("TMPDIR");
        if (dir == NULL) dir = "/tmp";
    }

    /* Retire le(s) séparateur(s) final(aux) pour éviter un double séparateur. */
    size_t dirLen = strlen(dir);
    while (dirLen > 0 && (dir[dirLen - 1] == '/' || dir[dirLen - 1] == '\\'))
        dirLen--;

    /* 128 bits de hasard -> 32 chars hex. Aucune réservation de fichier (contrat
     * « ne crée pas ») : c'est l'imprévisibilité du nom qui protège, pas un fd
     * conservé ni une création atomique. L'appelant crée le fichier lui-même. */
    char hex[33];
    if (!owl_temp_random_hex(hex, 16)) { out_chemin[0] = '\0'; return false; }

    int len = snprintf(out_chemin, cap, "%.*s/%s_%s.%s",
                       (int)dirLen, dir, prefixe, hex, ext);
    if (len < 0 || (size_t)len >= cap) { out_chemin[0] = '\0'; return false; }
    return true;
}
