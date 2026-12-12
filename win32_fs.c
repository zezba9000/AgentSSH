#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <wchar.h>

#include "assh.h"

#define NATIVE_CAP (2 * PATH_CAP + 8)
/* Empty for ordinary drive navigation; otherwise the native --root path. */
static WCHAR root[PATH_CAP + 4];

static int local_drive(WCHAR letter)
{
    WCHAR drive[] = L"C:\\";
    UINT type;
    if (!((letter >= L'A' && letter <= L'Z') || (letter >= L'a' && letter <= L'z')))
        return 0;
    drive[0] = letter;
    type = GetDriveTypeW(drive);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE ||
           type == DRIVE_CDROM || type == DRIVE_RAMDISK;
}

static int directory(const WCHAR *name)
{
    DWORD attr = GetFileAttributesW(name);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

int fs_init(const char *path, char *start)
{
    WCHAR input[PATH_CAP];
    DWORD n, i;
    if (path && !*path) return 0;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path ? path : ".", -1,
                             input, PATH_CAP)) return 0;
    /* Only local drive paths. Extended syntax avoids DOS device aliases. */
    wcscpy(root, L"\\\\?\\");
    n = GetFullPathNameW(input, PATH_CAP, root + 4, NULL);
    if (n < 3 || n >= PATH_CAP || root[5] != L':' || root[6] != L'\\' ||
        !local_drive(root[4])) return 0;
    while (n > 3 && root[n + 3] == L'\\') {
        --n;
        root[4 + n] = L'\0';
    }
    if (!directory(root)) return 0;
    if (path) {
        strcpy(start, "/");
    } else {
        for (i = 4; i < 4 + n; ++i) {
            if (root[i] == L'\\') root[i] = L'/';
        }
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, root + 4, -1,
                                 start, PATH_CAP, NULL, NULL)) return 0;
        root[0] = L'\0';
    }
    return 1;
}

static int separator(char ch)
{
    return ch == '/' || ch == '\\';
}

/* Keep a canonical UTF-8 session path: C:/foo normally, /foo with --root.
 * Never use Windows' process-wide current directory for relative paths. */
int fs_resolve(const char *cwd, const char *arg, char *path)
{
    size_t base = *root ? 1 : 3;
    size_t used;
    if (separator(arg[0]) && separator(arg[1])) return 0; /* UNC/device paths */
    if (arg[0] && arg[1] == ':') {
        char drive = arg[0];
        if (drive >= 'a' && drive <= 'z') drive = (char)(drive - 'a' + 'A');
        if (*root || drive < 'A' || drive > 'Z' || (arg[2] && !separator(arg[2]))) return 0;
        strcpy(path, "C:/");
        path[0] = drive;
        arg += 2;
    } else if (separator(*arg)) {
        memcpy(path, cwd, base);
        path[base] = '\0';
    } else {
        strcpy(path, cwd);
    }
    if (strpbrk(arg, ":*?\"<>|")) return 0;
    used = strlen(path);
    while (*arg) {
        size_t n;
        while (separator(*arg)) ++arg;
        n = strcspn(arg, "/\\");
        if (!n) break;
        if (n == 2 && !memcmp(arg, "..", 2)) {
            if (used == base && *root) return 0;
            while (used > base && path[used - 1] != '/') --used;
            if (used > base) --used;
        } else if (n != 1 || *arg != '.') {
            if (used + (used > base) + n >= PATH_CAP) return 0;
            if (used > base) path[used++] = '/';
            memcpy(path + used, arg, n);
            used += n;
        }
        arg += n;
    }
    path[used] = '\0';
    return 1;
}

/* Walk every component, rejecting junctions and other reparse points.
 * The exported tree must be trusted not to change during lookup. */
static int lookup(const char *path, WCHAR *name, int want_directory)
{
    WCHAR relative[PATH_CAP], *part;
    size_t used;
    if (*root) {
        wcscpy(name, root);
    } else {
        if (!local_drive((WCHAR)path[0]) || path[1] != ':') return 0;
        wcscpy(name, L"\\\\?\\C:\\");
        name[4] = (WCHAR)path[0];
        path += 2;
    }
    used = wcslen(name);
    if (*path != '/' || strpbrk(path, "\\:*?\"<>|") || !directory(name)) return 0;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path + 1, -1,
                             relative, PATH_CAP)) return 0;
    part = relative;
    if (!*part) return want_directory;
    while (*part) {
        WCHAR *end = wcschr(part, L'/');
        size_t n;
        DWORD attr;
        if (end) *end = L'\0';
        n = wcslen(part);
        if (!n || part[n - 1] == L'.' || part[n - 1] == L' ') return 0;
        if (name[used - 1] != L'\\') name[used++] = L'\\';
        wcscpy(name + used, part);
        used += n;
        attr = GetFileAttributesW(name);
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT))
            return 0;
        if (!end) return !!(attr & FILE_ATTRIBUTE_DIRECTORY) == want_directory;
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) return 0;
        part = end + 1;
    }
    return 0;
}

int fs_directory(const char *path)
{
    WCHAR name[NATIVE_CAP];
    return lookup(path, name, 1);
}

int fs_list(const char *path, char *output)
{
    WCHAR name[NATIVE_CAP];
    WIN32_FIND_DATAW item;
    HANDLE search;
    size_t used = 0;
    strcpy(output, "Directory unavailable.");
    if (!lookup(path, name, 1)) return 0;
    if (name[wcslen(name) - 1] != L'\\') wcscat(name, L"\\");
    wcscat(name, L"*");
    search = FindFirstFileW(name, &item);
    if (search == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return 0;
        output[0] = '\0';
        return 1;
    }
    do {
        char entry[4 * MAX_PATH];
        int bytes;
        if (!wcscmp(item.cFileName, L".") || !wcscmp(item.cFileName, L"..") ||
            (item.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, item.cFileName,
                                    -1, entry, sizeof(entry), NULL, NULL);
        if (!bytes || !valid_line(entry)) continue;
        if (used + (size_t)bytes + 1 > OUTPUT_MAX) {
            FindClose(search);
            strcpy(output, "Directory listing exceeds 64 KiB.");
            return 0;
        }
        memcpy(output + used, entry, (size_t)bytes - 1);
        used += (size_t)bytes - 1;
        if (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) output[used++] = '/';
        output[used++] = '\n';
    } while (FindNextFileW(search, &item));
    if (GetLastError() != ERROR_NO_MORE_FILES) {
        FindClose(search);
        strcpy(output, "Directory read failed.");
        return 0;
    }
    FindClose(search);
    output[used] = '\0';
    return 1;
}

int fs_cat(const char *path, char *output)
{
    WCHAR name[NATIVE_CAP];
    HANDLE file;
    DWORD count = 0;
    BOOL ok;
    strcpy(output, "File unavailable.");
    if (!lookup(path, name, 0)) return 0;
    file = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                       FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    ok = GetFileType(file) == FILE_TYPE_DISK &&
         ReadFile(file, output, OUTPUT_MAX + 1, &count, NULL);
    CloseHandle(file);
    if (!ok || count > OUTPUT_MAX || !valid_text(output, count, 1)) {
        strcpy(output, "Expected a readable UTF-8 text file of at most 64 KiB.");
        return 0;
    }
    output[count] = '\0';
    return 1;
}
