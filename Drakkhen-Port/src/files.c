/* files.c -- whole-file read/write for the platform interface.
 * Plain portable C, shared by the SDL2 and stub implementations.
 *
 * Integration: this is the ONE place filename case is
 * resolved.  Every loader used to duplicate an as-given -> UPPER
 * -> lower trial, which never found an arbitrary mixed-case
 * spelling (Game_Vga.7c1, Perso.Sav, Drk1) on a case-sensitive
 * filesystem.  drak_read_file / drak_write_file (and the BPE
 * disk reader, via drak_resolve_path_case_insensitive) now
 * resolve the basename by scanning its directory, with the
 * legacy preference order preserved: exact, then all-upper,
 * then all-lower, then a unique mixed-case entry.  Several
 * distinct mixed-case entries with no exact/upper/lower entry
 * are ambiguous and fail closed instead of opening a
 * possibly-wrong file.  The directory part is used as given.
 *
 * Paths are UTF-8 everywhere.  On Windows every
 * operation below converts to UTF-16 and uses the wide APIs
 * (the ANSI ones interpret the path in the system code page
 * and fail past MAX_PATH); absolute paths that need it get the
 * \\?\ long-path prefix.  drak_write_file replaces atomically
 * (unique temp file in the same directory + fsync + rename /
 * MoveFileExW), so a crash or full disk cannot truncate the
 * previous save.
 */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if !defined(_WIN32) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif

#include "drakkhen/platform.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <shellapi.h>
#include <sys/stat.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Test-only allocation fault injection: while armed,
 * drak_read_file's malloc fails as if it returned NULL, after
 * `skip` successful attempts, for `count` attempts. Production
 * code never arms it.  The case resolver allocates nothing, so
 * it never consumes the counters. */
static int g_alloc_fail_skip;
static int g_alloc_fail_count;

void drak_read_file_fail_alloc_for_test(int skip, int count) {
    g_alloc_fail_skip = skip > 0 ? skip : 0;
    g_alloc_fail_count = count > 0 ? count : 0;
}

static void *files_malloc(size_t size) {
    if (g_alloc_fail_skip > 0) {
        g_alloc_fail_skip--;
    } else if (g_alloc_fail_count > 0) {
        g_alloc_fail_count--;
        return NULL;
    }
    return malloc(size);
}

/* ---- UTF-8 path wrappers ---- */

#ifdef _WIN32
/* UTF-8 -> UTF-16 (malloc'd).  Invalid UTF-8 falls back to the
 * ANSI code page, preserving the earlier behaviour for a
 * legacy ANSI path instead of failing outright. */
static wchar_t *utf8_to_wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1,
                                NULL, 0);
    wchar_t *w;
    if (n <= 0)
        n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    if (n <= 0)
        return NULL;
    w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (!w)
        return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w,
                            n) <= 0 &&
        MultiByteToWideChar(CP_ACP, 0, s, -1, w, n) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

static char *wide_to_utf8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL,
                                NULL);
    char *s;
    if (n <= 0)
        return NULL;
    s = (char *)malloc((size_t)n);
    if (!s)
        return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) <= 0) {
        free(s);
        return NULL;
    }
    return s;
}

static bool wide_is_sep(wchar_t c) { return c == L'/' || c == L'\\'; }

/* UTF-8 path -> wide path for the Win32 APIs (malloc'd), with
 * the \\?\ prefix when the absolute form is long enough to hit
 * MAX_PATH.  Relative paths stay relative (the caller's cwd
 * semantics are preserved) unless their absolute form is long.
 * Extended/device paths (\\?\, \\.\) pass through untouched;
 * UNC paths become \\?\UNC\... when prefixed.  The prefixed
 * form requires backslashes, so '/' is normalised there. */
static wchar_t *wide_path(const char *path) {
    wchar_t *w = utf8_to_wide(path);
    wchar_t *abs_path = NULL;
    size_t len;
    bool is_unc, is_abs;
    if (!w)
        return NULL;
    len = wcslen(w);
    if (len >= 4 && w[0] == L'\\' && w[1] == L'\\' &&
        (w[2] == L'?' || w[2] == L'.') && w[3] == L'\\')
        return w; /* already extended/device */
    is_unc = len >= 3 && wide_is_sep(w[0]) && wide_is_sep(w[1]) &&
             !wide_is_sep(w[2]);
    is_abs = is_unc ||
             (len >= 3 && w[1] == L':' && wide_is_sep(w[2]));
    if (!is_abs) {
        /* Relative, drive-relative (C:foo) or root-relative
         * (\foo): only the absolute form tells us whether the
         * long-path prefix is needed. */
        DWORD need = GetFullPathNameW(w, 0, NULL, NULL);
        if (need == 0)
            return w;
        abs_path = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
        if (!abs_path)
            return w;
        if (GetFullPathNameW(w, need, abs_path, NULL) == 0) {
            free(abs_path);
            return w;
        }
        if (wcslen(abs_path) < 240) {
            free(abs_path);
            return w; /* short: keep the caller's spelling */
        }
        free(w);
        w = abs_path;
        len = wcslen(w);
        is_unc = len >= 3 && wide_is_sep(w[0]) && wide_is_sep(w[1]) &&
                 !wide_is_sep(w[2]);
        is_abs = true;
    }
    if (len < 240)
        return w;
    {
        /* Prefix: \\?\ + path, or \\?\UNC\ + path past the
         * leading pair of separators. */
        const wchar_t *prefix = is_unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
        size_t skip = is_unc ? 2 : 0;
        size_t plen = wcslen(prefix);
        wchar_t *out = (wchar_t *)malloc((plen + len - skip + 1) *
                                         sizeof(wchar_t));
        size_t i;
        if (!out)
            return w;
        memcpy(out, prefix, plen * sizeof(wchar_t));
        memcpy(out + plen, w + skip, (len - skip + 1) * sizeof(wchar_t));
        for (i = plen; out[i]; i++) {
            if (out[i] == L'/')
                out[i] = L'\\';
        }
        free(w);
        return out;
    }
}
#endif /* _WIN32 */

#ifdef _WIN32
/* True when an existing file's ACL denies this user write
 * access.  The read-only attribute alone missed that case:
 * MoveFileExW replace needs only directory delete rights, so
 * it silently replaced another user's save where a truncating
 * write would have failed (the POSIX access(W_OK) twin).  A
 * sharing violation is not a denial -- the replace itself
 * will report it -- so only ERROR_ACCESS_DENIED counts. */
static bool windows_write_denied(const wchar_t *wp) {
    HANDLE h = CreateFileW(wp, GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE |
                               FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        return false;
    }
    return GetLastError() == ERROR_ACCESS_DENIED;
}
#endif

FILE *drak_fopen_utf8(const char *path, const char *mode) {
    if (!path || !mode)
        return NULL;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(path);
        wchar_t *wm = utf8_to_wide(mode);
        FILE *f = NULL;
        if (wp && wm)
            f = _wfopen(wp, wm);
        free(wp);
        free(wm);
        return f;
    }
#else
    return fopen(path, mode);
#endif
}

bool drak_remove_utf8(const char *path) {
    if (!path)
        return false;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(path);
        bool ok = false;
        if (wp) {
            ok = DeleteFileW(wp) != 0;
            if (!ok)
                ok = RemoveDirectoryW(wp) != 0;
        }
        free(wp);
        return ok;
    }
#else
    return remove(path) == 0;
#endif
}

bool drak_replace_utf8(const char *tmp_path, const char *path) {
    if (!tmp_path || !path)
        return false;
#ifdef _WIN32
    {
        wchar_t *wt = wide_path(tmp_path);
        wchar_t *wp = wide_path(path);
        bool ok = false;
        if (wt && wp)
            ok = MoveFileExW(wt, wp, MOVEFILE_REPLACE_EXISTING |
                                         MOVEFILE_WRITE_THROUGH) != 0;
        free(wt);
        free(wp);
        return ok;
    }
#else
    return rename(tmp_path, path) == 0;
#endif
}

bool drak_mkdir_utf8(const char *path) {
    if (!path)
        return false;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(path);
        bool ok = wp && CreateDirectoryW(wp, NULL) != 0;
        free(wp);
        return ok;
    }
#else
    return mkdir(path, 0777) == 0;
#endif
}

bool drak_stat_utf8(const char *path, bool *is_dir, uint64_t *size,
                    int64_t *mtime) {
    if (!path)
        return false;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(path);
        struct _stat64 st = {0};
        bool ok = wp && _wstat64(wp, &st) == 0;
        free(wp);
        if (!ok)
            return false;
        if (is_dir)
            *is_dir = (st.st_mode & _S_IFMT) == _S_IFDIR;
        if (size)
            *size = st.st_size > 0 ? (uint64_t)st.st_size : 0;
        if (mtime)
            *mtime = (int64_t)st.st_mtime;
        return true;
    }
#else
    {
        struct stat st;
        if (stat(path, &st) != 0)
            return false;
        if (is_dir)
            *is_dir = S_ISDIR(st.st_mode);
        if (size)
            *size = st.st_size > 0 ? (uint64_t)st.st_size : 0;
        if (mtime)
            *mtime = (int64_t)st.st_mtime;
        return true;
    }
#endif
}

bool drak_is_regular_file_utf8(const char *path) {
    if (!path)
        return false;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(path);
        HANDLE h = wp ? CreateFileW(wp, FILE_READ_ATTRIBUTES,
                                    FILE_SHARE_READ |
                                        FILE_SHARE_WRITE |
                                        FILE_SHARE_DELETE,
                                    NULL, OPEN_EXISTING, 0, NULL)
                      : INVALID_HANDLE_VALUE;
        bool ok = false;
        free(wp);
        if (h != INVALID_HANDLE_VALUE) {
            ok = GetFileType(h) == FILE_TYPE_DISK;
            CloseHandle(h);
        }
        return ok;
    }
#else
    {
        struct stat st;
        return stat(path, &st) == 0 && S_ISREG(st.st_mode);
    }
#endif
}

FILE *drak_fopen_regular_read_utf8(const char *path) {
    if (!path)
        return NULL;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(path);
        HANDLE h = wp ? CreateFileW(wp, GENERIC_READ,
                                    FILE_SHARE_READ |
                                        FILE_SHARE_WRITE |
                                        FILE_SHARE_DELETE,
                                    NULL, OPEN_EXISTING, 0, NULL)
                      : INVALID_HANDLE_VALUE;
        FILE *f = NULL;
        free(wp);
        if (h == INVALID_HANDLE_VALUE)
            return NULL;
        if (GetFileType(h) != FILE_TYPE_DISK) {
            CloseHandle(h);
            return NULL;
        }
        {
            int fd = _open_osfhandle((intptr_t)h, _O_RDONLY);
            if (fd >= 0)
                f = _fdopen(fd, "rb");
            if (!f) {
                if (fd >= 0)
                    _close(fd);
                else
                    CloseHandle(h);
            }
        }
        return f;
    }
#else
    {
        /* O_NONBLOCK makes opening a FIFO succeed at once
         * instead of waiting for a writer; fstat on the
         * descriptor then decides, with no check/open race.
         * It is cleared again for the (regular) file. */
        int fd = open(path, O_RDONLY | O_NONBLOCK
#ifdef O_CLOEXEC
                                | O_CLOEXEC
#endif
                     );
        struct stat st;
        FILE *f;
        int flags;
        if (fd < 0)
            return NULL;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            close(fd);
            return NULL;
        }
        flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0)
            (void)fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
        f = fdopen(fd, "rb");
        if (!f)
            close(fd);
        return f;
    }
#endif
}

bool drak_path_exists_utf8(const char *path) {
    if (!path)
        return false;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(path);
        bool ok = wp && GetFileAttributesW(wp) !=
                            INVALID_FILE_ATTRIBUTES;
        free(wp);
        return ok;
    }
#else
    {
        struct stat st;
        return lstat(path, &st) == 0;
    }
#endif
}

bool drak_sync_file(FILE *fp) {
    if (!fp || fflush(fp) != 0)
        return false;
#ifdef _WIN32
    {
        int fd = _fileno(fp);
        HANDLE h = fd >= 0 ? (HANDLE)_get_osfhandle(fd)
                           : INVALID_HANDLE_VALUE;
        return h != INVALID_HANDLE_VALUE && FlushFileBuffers(h);
    }
#else
    return fsync(fileno(fp)) == 0;
#endif
}

bool drak_sync_directory_utf8(const char *path) {
    if (!path || !path[0])
        return false;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(path);
        HANDLE h = wp ? CreateFileW(wp, GENERIC_WRITE,
                                    FILE_SHARE_READ |
                                        FILE_SHARE_WRITE |
                                        FILE_SHARE_DELETE,
                                    NULL, OPEN_EXISTING,
                                    FILE_FLAG_BACKUP_SEMANTICS, NULL)
                      : INVALID_HANDLE_VALUE;
        bool ok = false;
        free(wp);
        if (h != INVALID_HANDLE_VALUE) {
            ok = FlushFileBuffers(h) != 0;
            CloseHandle(h);
        }
        return ok;
    }
#else
    {
        int fd = open(path, O_RDONLY
#ifdef O_CLOEXEC
                                | O_CLOEXEC
#endif
                     );
        bool ok;
        if (fd < 0)
            return false;
        ok = fsync(fd) == 0;
        close(fd);
        return ok;
    }
#endif
}

char *drak_getenv_utf8(const char *name) {
    if (!name)
        return NULL;
#ifdef _WIN32
    {
        wchar_t *wn = utf8_to_wide(name);
        const wchar_t *wv = wn ? _wgetenv(wn) : NULL;
        char *out = wv ? wide_to_utf8(wv) : NULL;
        free(wn);
        return out;
    }
#else
    {
        const char *v = getenv(name);
        size_t len;
        char *out;
        if (!v)
            return NULL;
        len = strlen(v) + 1;
        out = (char *)malloc(len);
        if (out)
            memcpy(out, v, len);
        return out;
    }
#endif
}

void drak_utf8_argv(int *argc, char ***argv) {
#ifdef _WIN32
    int wargc = 0;
    wchar_t **wargv;
    char **out;
    int i;
    if (!argc || !argv)
        return;
    wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv || wargc <= 0)
        return;
    out = (char **)calloc((size_t)wargc + 1, sizeof(char *));
    if (!out) {
        LocalFree(wargv);
        return;
    }
    for (i = 0; i < wargc; i++) {
        out[i] = wide_to_utf8(wargv[i]);
        if (!out[i]) {
            while (--i >= 0)
                free(out[i]);
            free(out);
            LocalFree(wargv);
            return; /* keep the ANSI argv */
        }
    }
    LocalFree(wargv);
    *argc = wargc;
    *argv = out; /* intentionally leaked: process lifetime */
#else
    (void)argc;
    (void)argv;
#endif
}

/* ---- case-insensitive basename resolution ---- */

/* Longest resolved path the internal read/write fallback will
 * build.  Longer exact paths still open directly; only the
 * case-variant fallback is unavailable for them. */
#define DRAK_RESOLVED_PATH_MAX DRAK_PATH_MAX

typedef enum {
    RESOLVE_NONE = 0,     /* no matching entry (or unusable path) */
    RESOLVE_FOUND,        /* `out` holds the actual path */
    RESOLVE_AMBIGUOUS     /* several mixed-case entries, no winner */
} resolve_status;

static char ascii_fold(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool name_equal_folded(const char *a, const char *b) {
    while (*a && *b) {
        if (ascii_fold(*a) != ascii_fold(*b))
            return false;
        a++;
        b++;
    }
    return *a == *b;
}

/* Preference rank of an existing entry `entry` for the requested
 * basename `want` (already known to match case-insensitively):
 * 0 exact, 1 all-upper spelling, 2 all-lower spelling, 3 any
 * other mixed case.  Ranks 0-2 name one specific spelling, so
 * they can never tie between distinct entries. */
static int entry_rank(const char *want, const char *entry) {
    bool is_upper = true, is_lower = true;
    size_t i;
    if (strcmp(want, entry) == 0)
        return 0;
    for (i = 0; entry[i]; i++) {
        char c = entry[i];
        if (c >= 'a' && c <= 'z')
            is_upper = false;
        if (c >= 'A' && c <= 'Z')
            is_lower = false;
    }
    if (is_upper)
        return 1;
    if (is_lower)
        return 2;
    return 3;
}

typedef struct {
    const char *want;                 /* requested basename */
    char best[DRAK_RESOLVED_PATH_MAX]; /* best entry name so far */
    int best_rank;                    /* 4 = nothing yet */
    bool ambiguous;                   /* tie at rank 3 */
} resolve_scan;

static void resolve_consider(resolve_scan *scan, const char *entry) {
    int rank;
    if (!name_equal_folded(scan->want, entry))
        return;
    if (strlen(entry) >= sizeof(scan->best))
        return;
    rank = entry_rank(scan->want, entry);
    if (rank < scan->best_rank) {
        strcpy(scan->best, entry);
        scan->best_rank = rank;
        scan->ambiguous = false;
    } else if (rank == 3 && scan->best_rank == 3 &&
               strcmp(scan->best, entry) != 0) {
        scan->ambiguous = true;
    }
}

static resolve_status resolve_path(const char *path, char *out,
                                   size_t out_size) {
    const char *sep = NULL;
    const char *base;
    const char *p;
    char dir[DRAK_RESOLVED_PATH_MAX];
    size_t dir_len, base_len, prefix_len;
    resolve_scan scan;

    if (!path || !out || out_size == 0)
        return RESOLVE_NONE;
    for (p = path; *p; p++) {
        /* Backslash is a separator only on Windows.
         * On POSIX it is a legal filename character, and
         * treating it as one scanned a nonexistent directory
         * for a file literally named e.g. "A\B.SAV" -- reads
         * missed it and writes created a second file. */
#ifdef _WIN32
        if (*p == '/' || *p == '\\')
#else
        if (*p == '/')
#endif
            sep = p;
    }
#ifdef _WIN32
    /* Drive-relative "C:PERSO.SAV": no separator, but the
     * basename starts after the drive and the directory to
     * scan is that drive's current directory ("C:"), not ".". */
    if (!sep && path[0] && path[1] == ':') {
        base = path + 2;
        prefix_len = 2;
        dir[0] = path[0];
        dir[1] = ':';
        dir[2] = '\0';
        goto have_dir;
    }
#endif
    base = sep ? sep + 1 : path;
    if (!sep) {
        strcpy(dir, ".");
        prefix_len = 0;
    } else if (sep == path) {
        dir[0] = *sep;
        dir[1] = '\0';
        prefix_len = 1;
    } else {
        dir_len = (size_t)(sep - path);
#ifdef _WIN32
        /* "C:/PERSO.SAV": scanning "C:" would scan the drive's
         * current directory; the root "C:/" is meant. */
        if (dir_len == 2 && path[1] == ':')
            dir_len = 3;
#endif
        if (dir_len >= sizeof(dir))
            return RESOLVE_NONE;
        memcpy(dir, path, dir_len);
        dir[dir_len] = '\0';
        prefix_len = (size_t)(sep - path) + 1;
    }
#ifdef _WIN32
have_dir:
#endif
    base_len = strlen(base);
    if (base_len == 0 || strcmp(base, ".") == 0 ||
        strcmp(base, "..") == 0)
        return RESOLVE_NONE;

    scan.want = base;
    scan.best[0] = '\0';
    scan.best_rank = 4;
    scan.ambiguous = false;

#ifdef _WIN32
    {
        char pattern[DRAK_RESOLVED_PATH_MAX + 4];
        WIN32_FIND_DATAW fd = {0};
        HANDLE h;
        wchar_t *wpattern;
        size_t dl = strlen(dir);
        if (dl + 3 > sizeof(pattern))
            return RESOLVE_NONE;
        memcpy(pattern, dir, dl);
        /* A drive-relative directory "C:" means that drive's
         * current directory, so its scan pattern is "C:*";
         * appending a separator first ("C:\\*") would scan
         * the drive root and could resolve to a different
         * file than the one the caller named. */
        if (dl == 2 && dir[1] == ':') {
            /* no separator */
        } else if (dl == 0 ||
                   (dir[dl - 1] != '/' && dir[dl - 1] != '\\')) {
            pattern[dl++] = '\\';
        }
        pattern[dl++] = '*';
        pattern[dl] = '\0';
        wpattern = wide_path(pattern);
        if (!wpattern)
            return RESOLVE_NONE;
        h = FindFirstFileW(wpattern, &fd);
        free(wpattern);
        if (h == INVALID_HANDLE_VALUE)
            return RESOLVE_NONE;
        do {
            char *entry = wide_to_utf8(fd.cFileName);
            if (entry) {
                resolve_consider(&scan, entry);
                free(entry);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
#else
    {
        DIR *d = opendir(dir);
        struct dirent *de;
        if (!d)
            return RESOLVE_NONE;
        while ((de = readdir(d)) != NULL)
            resolve_consider(&scan, de->d_name);
        closedir(d);
    }
#endif

    if (scan.best_rank == 4)
        return RESOLVE_NONE;
    if (scan.ambiguous)
        return RESOLVE_AMBIGUOUS;
    if (prefix_len + strlen(scan.best) + 1 > out_size)
        return RESOLVE_NONE;
    memcpy(out, path, prefix_len);
    strcpy(out + prefix_len, scan.best);
    return RESOLVE_FOUND;
}

bool drak_resolve_path_case_insensitive(const char *path, char *out,
                                        size_t out_size) {
    return resolve_path(path, out, out_size) == RESOLVE_FOUND;
}

/* ---- whole-file read/write ---- */

static uint8_t *read_open_file(FILE *f, size_t *out_len) {
    /* Read to EOF instead of trusting a seek-to-end size: a
     * procfs/sysfs file reports size 0 but has content (it used
     * to come back as an empty success), and a file that grows
     * between sizing and reading was silently truncated to the
     * old size.  The cap is enforced as bytes arrive, so an
     * endless or oversized file still fails; growth goes
     * through files_malloc so the allocation fault hook keeps
     * counting every allocation. */
    size_t cap = 8192;
    size_t got = 0;
    uint8_t *buf = (uint8_t *)files_malloc(cap);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    for (;;) {
        size_t n;
        if (got == cap) {
            size_t new_cap = cap * 2;
            uint8_t *grown;
            if (new_cap > (size_t)DRAK_WHOLE_FILE_MAX + 1)
                new_cap = (size_t)DRAK_WHOLE_FILE_MAX + 1;
            if (new_cap == cap) {
                free(buf);
                fclose(f);
                return NULL; /* over the whole-file cap */
            }
            grown = (uint8_t *)files_malloc(new_cap);
            if (!grown) {
                free(buf);
                fclose(f);
                return NULL;
            }
            memcpy(grown, buf, got);
            free(buf);
            buf = grown;
            cap = new_cap;
        }
        n = fread(buf + got, 1, cap - got, f);
        got += n;
        if (n == 0) {
            if (ferror(f)) {
                free(buf);
                fclose(f);
                return NULL;
            }
            break; /* EOF */
        }
        if (got > (size_t)DRAK_WHOLE_FILE_MAX) {
            free(buf);
            fclose(f);
            return NULL;
        }
    }
    fclose(f);
    if (out_len)
        *out_len = got;
    return buf;
}

uint8_t *drak_read_file(const char *path, size_t *out_len) {
    FILE *f;
    if (!path)
        return NULL;
    /* Only regular files are read: opening a FIFO blocks until
     * a writer appears, a device can feed bytes forever, and
     * a directory used to come back as an empty success.  An
     * existing non-regular exact path fails here rather than
     * falling through to a different case spelling. */
    if (!drak_is_regular_file_utf8(path)) {
        bool is_dir;
        if (drak_stat_utf8(path, &is_dir, NULL, NULL))
            return NULL;
        /* Absent (or a dangling link): try another spelling
         * below, as an unopenable exact path always has. */
    } else {
        f = drak_fopen_regular_read_utf8(path);
        if (!f)
            return NULL; /* unreadable exact file: no fallback */
        return read_open_file(f, out_len);
    }
    {
        /* Exact spelling cannot be opened: resolve another case
         * spelling of the basename.  When the resolver returns
         * the exact path itself, the file exists but is
         * unreadable -- fail instead of opening a different
         * spelling's file.  An ambiguous name also fails. */
        char resolved[DRAK_RESOLVED_PATH_MAX];
        if (resolve_path(path, resolved, sizeof(resolved)) !=
                RESOLVE_FOUND ||
            strcmp(resolved, path) == 0)
            return NULL;
        f = drak_fopen_regular_read_utf8(resolved);
        if (!f)
            return NULL;
    }
    return read_open_file(f, out_len);
}

/* Write all bytes, flush, and sync to storage before closing. */
static bool write_and_sync(FILE *f, const uint8_t *data, size_t len) {
    bool ok = (len == 0) || (fwrite(data, 1, len, f) == len);
    if (ok && !drak_sync_file(f))
        ok = false;
    if (fclose(f) != 0)
        ok = false;
    return ok;
}

/* Direct (non-atomic) write, used only where atomic replace
 * would break a link: a symlink or hard-linked target is
 * written through so every name keeps seeing the new save. */
static bool write_direct(const char *target, const uint8_t *data,
                         size_t len) {
#ifndef _WIN32
    {
        /* Open without O_TRUNC, non-blocking, and check the
         * descriptor: a link swapped to a FIFO/device between
         * the caller's check and this open neither blocks nor
         * is truncated.  A dangling link still creates its
         * target, as before; only a regular file is then
         * truncated, in place, so links keep seeing the save. */
        int fd = open(target, O_WRONLY | O_CREAT | O_NONBLOCK
#ifdef O_CLOEXEC
                                  | O_CLOEXEC
#endif
                      ,
                      0666);
        struct stat st;
        FILE *f;
        int flags;
        if (fd < 0)
            return false;
        if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
            ftruncate(fd, 0) != 0 || lseek(fd, 0, SEEK_SET) < 0) {
            close(fd);
            return false;
        }
        flags = fcntl(fd, F_GETFL, 0);
        if (flags >= 0)
            (void)fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
        f = fdopen(fd, "wb");
        if (!f) {
            close(fd);
            return false;
        }
        return write_and_sync(f, data, len);
    }
#else
    FILE *f;
    /* A link whose target exists but is not a regular file
     * must not be opened for writing.  A dangling link still
     * creates its target, as before. */
    if (!drak_is_regular_file_utf8(target)) {
        bool is_dir;
        if (drak_stat_utf8(target, &is_dir, NULL, NULL))
            return false;
    }
    f = drak_fopen_utf8(target, "wb");
    if (!f)
        return false;
    return write_and_sync(f, data, len);
#endif
}

/* Directory prefix of `target` including its separator ("" for a
 * bare name, "C:" for a drive-relative name).  Returns its
 * length; the temp file must live here so the replace is a
 * same-directory rename, never a cross-device copy. */
static size_t target_dir_prefix(const char *target) {
    const char *sep = NULL;
    const char *p;
    for (p = target; *p; p++) {
#ifdef _WIN32
        if (*p == '/' || *p == '\\')
#else
        if (*p == '/')
#endif
            sep = p;
    }
    if (sep)
        return (size_t)(sep - target) + 1;
#ifdef _WIN32
    if (target[0] && target[1] == ':')
        return 2;
#endif
    return 0;
}

static unsigned long g_tmp_counter;

/* Create a uniquely named temp file next to `target`
 * (exclusive-create, so a stale or planted name is never
 * clobbered) and return it open for writing, with its path in
 * `tmp_out`.  NULL when no name could be created. */
static FILE *open_temp_beside(const char *target, char *tmp_out,
                              size_t tmp_size) {
    size_t prefix = target_dir_prefix(target);
    int attempt;
    for (attempt = 0; attempt < 100; attempt++) {
        int n = snprintf(tmp_out, tmp_size,
                         "%.*s.drakkhen-tmp-%ld-%lu-%d", (int)prefix,
                         target,
#ifdef _WIN32
                         (long)_getpid(),
#else
                         (long)getpid(),
#endif
                         g_tmp_counter++, attempt);
        FILE *f = NULL;
        if (n < 0 || (size_t)n >= tmp_size)
            return NULL;
#ifdef _WIN32
        {
            wchar_t *wp = wide_path(tmp_out);
            HANDLE h = wp ? CreateFileW(wp, GENERIC_WRITE, 0, NULL,
                                        CREATE_NEW,
                                        FILE_ATTRIBUTE_NORMAL, NULL)
                          : INVALID_HANDLE_VALUE;
            free(wp);
            if (h != INVALID_HANDLE_VALUE) {
                int fd = _open_osfhandle((intptr_t)h, 0);
                if (fd >= 0)
                    f = _fdopen(fd, "wb");
                if (!f) {
                    if (fd >= 0)
                        _close(fd);
                    else
                        CloseHandle(h);
                    (void)drak_remove_utf8(tmp_out);
                    return NULL;
                }
                return f;
            }
            if (GetLastError() != ERROR_FILE_EXISTS &&
                GetLastError() != ERROR_ALREADY_EXISTS)
                return NULL;
        }
#else
        {
            int fd = open(tmp_out, O_WRONLY | O_CREAT | O_EXCL, 0666);
            if (fd >= 0) {
                f = fdopen(fd, "wb");
                if (!f) {
                    close(fd);
                    (void)remove(tmp_out);
                    return NULL;
                }
                return f;
            }
            if (errno != EEXIST)
                return NULL;
        }
#endif
    }
    return NULL;
}

int drak_path_replace_state_utf8(const char *path) {
    char resolved[DRAK_RESOLVED_PATH_MAX];
    const char *target = path;
    resolve_status rs;
    if (!path || !path[0])
        return 2;
    rs = resolve_path(path, resolved, sizeof(resolved));
    /* Ambiguous mixed-case spellings: drak_write_file fails
     * on them, so the preflight must report blocked too --
     * reporting "absent" let multi-file writers replace the
     * earlier members before discovering this one could not
     * be written. */
    if (rs == RESOLVE_AMBIGUOUS)
        return 2;
    if (rs == RESOLVE_FOUND)
        target = resolved;
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(target);
        DWORD attrs = wp ? GetFileAttributesW(wp)
                         : INVALID_FILE_ATTRIBUTES;
        int state = 0;
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            DWORD err = GetLastError();
            free(wp);
            return (err == ERROR_FILE_NOT_FOUND ||
                    err == ERROR_PATH_NOT_FOUND)
                       ? 0
                       : 2;
        }
        if (attrs & FILE_ATTRIBUTE_DIRECTORY)
            state = 2;
        else if (attrs & FILE_ATTRIBUTE_READONLY)
            state = 2;
        else if (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT) &&
                 windows_write_denied(wp))
            state = 2;
        else if (attrs & FILE_ATTRIBUTE_REPARSE_POINT)
            state = 1;
        else {
            HANDLE h = CreateFileW(wp, FILE_READ_ATTRIBUTES,
                                   FILE_SHARE_READ |
                                       FILE_SHARE_WRITE |
                                       FILE_SHARE_DELETE,
                                   NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                BY_HANDLE_FILE_INFORMATION info = {0};
                if (GetFileInformationByHandle(h, &info) &&
                    info.nNumberOfLinks > 1)
                    state = 1;
                CloseHandle(h);
            }
        }
        free(wp);
        return state;
    }
#else
    {
        struct stat st;
        if (lstat(target, &st) != 0)
            return (errno == ENOENT || errno == ENOTDIR) ? 0 : 2;
        if (S_ISLNK(st.st_mode)) {
            struct stat followed;
            /* Write-through only when the target is a regular
             * file or does not exist yet; a link to a FIFO or
             * device would block the write open. */
            if (stat(target, &followed) == 0 &&
                !S_ISREG(followed.st_mode))
                return 2;
            return 1;
        }
        if (!S_ISREG(st.st_mode))
            return 2;
        if ((st.st_mode & 0222) == 0)
            return 2;
        /* A write bit for somebody is not write permission for
         * this user: a save owned by another user (mode 0600)
         * in a writable directory was reported writable and
         * the atomic rename replaced it -- and, with the mode
         * preserved, locked the owner out of their own save.
         * A truncating write would have failed; so must this. */
        if (access(target, W_OK) != 0)
            return 2;
        if (st.st_nlink > 1)
            return 1;
        return 0;
    }
#endif
}

/* True when both paths name the same existing file, following
 * links and resolving each basename case-insensitively as the
 * read/write paths do.  False when either path does not exist
 * (or cannot be identified): a not-yet-created target cannot
 * alias an existing one.  Multi-file writers use this to fail
 * closed when two outputs (or an output and an input template)
 * are linked to one file, where writing each in turn would
 * leave every name holding the last member's bytes. */
bool drak_paths_same_file_utf8(const char *a, const char *b) {
    char resolved_a[DRAK_RESOLVED_PATH_MAX];
    char resolved_b[DRAK_RESOLVED_PATH_MAX];
    const char *target_a = a;
    const char *target_b = b;
    if (!a || !a[0] || !b || !b[0])
        return false;
    if (resolve_path(a, resolved_a, sizeof(resolved_a)) ==
        RESOLVE_FOUND)
        target_a = resolved_a;
    if (resolve_path(b, resolved_b, sizeof(resolved_b)) ==
        RESOLVE_FOUND)
        target_b = resolved_b;
#ifdef _WIN32
    {
        wchar_t *wa = wide_path(target_a);
        wchar_t *wb = wide_path(target_b);
        HANDLE ha = INVALID_HANDLE_VALUE;
        HANDLE hb = INVALID_HANDLE_VALUE;
        BY_HANDLE_FILE_INFORMATION ia = {0}, ib = {0};
        bool same = false;
        if (wa)
            ha = CreateFileW(wa, FILE_READ_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE |
                                 FILE_SHARE_DELETE,
                             NULL, OPEN_EXISTING, 0, NULL);
        if (wb)
            hb = CreateFileW(wb, FILE_READ_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE |
                                 FILE_SHARE_DELETE,
                             NULL, OPEN_EXISTING, 0, NULL);
        if (ha != INVALID_HANDLE_VALUE &&
            hb != INVALID_HANDLE_VALUE &&
            GetFileInformationByHandle(ha, &ia) &&
            GetFileInformationByHandle(hb, &ib))
            same = ia.dwVolumeSerialNumber ==
                       ib.dwVolumeSerialNumber &&
                   ia.nFileIndexHigh == ib.nFileIndexHigh &&
                   ia.nFileIndexLow == ib.nFileIndexLow;
        if (ha != INVALID_HANDLE_VALUE)
            CloseHandle(ha);
        if (hb != INVALID_HANDLE_VALUE)
            CloseHandle(hb);
        free(wa);
        free(wb);
        return same;
    }
#else
    {
        struct stat sa, sb;
        if (stat(target_a, &sa) != 0 || stat(target_b, &sb) != 0)
            return false;
        return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
    }
#endif
}

bool drak_write_file(const char *path, const uint8_t *data, size_t len) {
    char resolved[DRAK_RESOLVED_PATH_MAX];
    char tmp_path[DRAK_RESOLVED_PATH_MAX + 64];
    const char *target = path;
    FILE *f;
    bool ok;
#ifndef _WIN32
    struct stat st;
    bool have_mode = false;
    mode_t keep_mode = 0;
#endif
    if (!path || (!data && len > 0))
        return false;
    /* Reuse an existing spelling (exact/upper/lower/unique
     * mixed); create the exact path when none exists; fail on
     * ambiguous mixed-case spellings rather than guessing. */
    switch (resolve_path(path, resolved, sizeof(resolved))) {
    case RESOLVE_FOUND:
        target = resolved;
        break;
    case RESOLVE_AMBIGUOUS:
        return false;
    case RESOLVE_NONE:
        break;
    }
    /* Inspect an existing target: atomic replace must not
     * silently succeed where a truncating write would fail
     * (read-only file, directory), nor break links. */
#ifdef _WIN32
    {
        wchar_t *wp = wide_path(target);
        DWORD attrs = wp ? GetFileAttributesW(wp)
                         : INVALID_FILE_ATTRIBUTES;
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
                free(wp);
                return false;
            }
            if (attrs & FILE_ATTRIBUTE_READONLY) {
                free(wp);
                return false;
            }
            if (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT) &&
                windows_write_denied(wp)) {
                free(wp);
                return false;
            }
            if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
                free(wp);
                return write_direct(target, data, len);
            }
            /* Hard-linked target: write through. */
            {
                HANDLE h = CreateFileW(wp, FILE_READ_ATTRIBUTES,
                                       FILE_SHARE_READ |
                                           FILE_SHARE_WRITE |
                                           FILE_SHARE_DELETE,
                                       NULL, OPEN_EXISTING, 0, NULL);
                if (h != INVALID_HANDLE_VALUE) {
                    BY_HANDLE_FILE_INFORMATION info = {0};
                    bool linked =
                        GetFileInformationByHandle(h, &info) &&
                        info.nNumberOfLinks > 1;
                    CloseHandle(h);
                    if (linked) {
                        free(wp);
                        return write_direct(target, data, len);
                    }
                }
            }
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND &&
                   GetLastError() != ERROR_PATH_NOT_FOUND) {
            free(wp);
            return false;
        }
        free(wp);
    }
#else
    if (lstat(target, &st) == 0) {
        if (S_ISLNK(st.st_mode) ||
            (S_ISREG(st.st_mode) && st.st_nlink > 1))
            return write_direct(target, data, len);
        if (!S_ISREG(st.st_mode))
            return false;
        if ((st.st_mode & 0222) == 0)
            return false; /* read-only: old fopen("wb") failed */
        if (access(target, W_OK) != 0)
            return false; /* another user's save: see above */
        have_mode = true;
        keep_mode = st.st_mode & 07777;
    } else if (errno != ENOENT && errno != ENOTDIR) {
        return false;
    }
#endif
    f = open_temp_beside(target, tmp_path, sizeof(tmp_path));
    if (!f) {
#ifndef _WIN32
        /* A writable save in a non-writable
         * directory could be written by the old direct path
         * but the atomic temp file cannot be created there
         * (proven as an unprivileged user: EACCES, save left
         * stale).  Fall back to the direct write for that
         * case only -- atomicity is impossible without
         * directory write access, and refusing loses the
         * save entirely.  have_mode means the target exists
         * and is a writable regular file. */
        if ((errno == EACCES || errno == EROFS) && have_mode)
            return write_direct(target, data, len);
#endif
        return false;
    }
#ifndef _WIN32
    if (have_mode)
        (void)fchmod(fileno(f), keep_mode);
#endif
    ok = write_and_sync(f, data, len);
    if (!ok) {
        (void)drak_remove_utf8(tmp_path);
        return false;
    }
    if (!drak_replace_utf8(tmp_path, target)) {
        (void)drak_remove_utf8(tmp_path);
        return false;
    }
    /* Best-effort directory sync so the rename itself is
     * durable; the replace has already happened, so a failure
     * here does not un-write the save. */
    {
        char dir[DRAK_RESOLVED_PATH_MAX];
        size_t prefix = target_dir_prefix(target);
        if (prefix == 0) {
            strcpy(dir, ".");
        } else if (prefix < sizeof(dir)) {
            memcpy(dir, target, prefix);
            dir[prefix] = '\0';
#ifdef _WIN32
            /* A drive-relative target ("C:PERSO.SAV") has the
             * prefix "C:"; its directory is that drive's
             * current directory, spelled "C:." for the sync
             * (plain "C:" is not a directory path there). */
            if (prefix == 2 && dir[1] == ':') {
                dir[2] = '.';
                dir[3] = '\0';
            }
#endif
        } else {
            dir[0] = '\0';
        }
        if (dir[0])
            (void)drak_sync_directory_utf8(dir);
    }
    return true;
}
