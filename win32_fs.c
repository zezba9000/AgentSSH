#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include <wchar.h>

#include "assh.h"

#define NATIVE_CAP (2 * PATH_CAP + 8)
static WCHAR root[PATH_CAP + 4];

static int directory(const WCHAR *name)
{
    DWORD attr = GetFileAttributesW(name);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

int fs_init(const char *path)
{
    WCHAR input[PATH_CAP];
    DWORD n;
    if (!*path || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                                       input, PATH_CAP)) return 0;
    /* Only local drive paths. Extended syntax avoids DOS device aliases. */
    wcscpy(root, L"\\\\?\\");
    n = GetFullPathNameW(input, PATH_CAP, root + 4, NULL);
    if (n < 3 || n >= PATH_CAP || root[5] != L':' || root[6] != L'\\') return 0;
    while (n > 3 && root[n + 3] == L'\\') {
        --n;
        root[4 + n] = L'\0';
    }
    return directory(root);
}

/* Walk every component, rejecting junctions and other reparse points.
 * The exported tree must be trusted not to change during lookup. */
static int lookup(const char *path, WCHAR *name, int want_directory)
{
    WCHAR relative[PATH_CAP], *part;
    size_t used = wcslen(root);
    if (*path != '/' || strpbrk(path, "\\:*?\"<>|") || !directory(root)) return 0;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path + 1, -1,
                             relative, PATH_CAP)) return 0;
    wcscpy(name, root);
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
