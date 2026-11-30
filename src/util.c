#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "util.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#endif

static const char *const kMediaExtensions[] = {
    "mp4",  "m4v",  "mkv",  "webm", "mov",  "avi",  "mpg", "mpeg", "m2ts",
    "ts",   "ogv",  "wmv",  "flv",  "3gp",  "gif",  "apng", "png", "jpg",
    "jpeg", "webp", "bmp",  "tif",  "tiff", "avif", "heic", "mts", "vob",
};

bool fafan_has_media_extension(const char *path)
{
    if (!path) {
        return false;
    }

    const char *dot = strrchr(path, '.');
    if (!dot || !dot[1]) {
        return false;
    }
    dot++;

    for (int i = 0; i < ARRAY_LEN(kMediaExtensions); i++) {
        if (SDL_strcasecmp(dot, kMediaExtensions[i]) == 0) {
            return true;
        }
    }
    return false;
}

bool fafan_has_board_extension(const char *path)
{
    if (!path) {
        return false;
    }
    const char *dot = strrchr(path, '.');
    return dot && SDL_strcasecmp(dot, ".fafan") == 0;
}

static bool path_sep(char c)
{
    return c == '/' || c == '\\';
}

bool fafan_path_is_absolute(const char *path)
{
    if (!path || !path[0]) {
        return false;
    }
#if defined(_WIN32)
    if (isalpha((unsigned char)path[0]) && path[1] == ':') {
        return true;
    }
    if (path_sep(path[0]) && path_sep(path[1])) {
        return true;
    }
#endif
    return path_sep(path[0]);
}

void fafan_path_dirname(const char *path, char *buf, size_t buflen)
{
    if (!buf || buflen == 0) {
        return;
    }
    if (!path || !path[0]) {
        buf[0] = '\0';
        return;
    }
    int last = -1;
    for (int i = 0; path[i]; i++) {
        if (path_sep(path[i])) {
            last = i;
        }
    }
    if (last < 0) {
        fafan_strlcpy(buf, ".", buflen);
        return;
    }
    size_t n = (size_t)last;
    if (last == 0) {
        n = 1;
    } else if (last == 2 && isalpha((unsigned char)path[0]) && path[1] == ':') {
        n = 3;
    }
    if (n >= buflen) {
        n = buflen - 1;
    }
    memcpy(buf, path, n);
    buf[n] = '\0';
}

void fafan_path_join(const char *dir, const char *name, char *buf, size_t buflen)
{
    if (!buf || buflen == 0) {
        return;
    }
    if (!dir || !dir[0] || !name || fafan_path_is_absolute(name)) {
        fafan_strlcpy(buf, name ? name : "", buflen);
        return;
    }
    size_t n = strlen(dir);
    bool sep = n > 0 && path_sep(dir[n - 1]);
    SDL_snprintf(buf, buflen, "%s%s%s", dir, sep ? "" : "/", name);
}

void fafan_path_absolute(const char *path, char *buf, size_t buflen)
{
    if (!buf || buflen == 0) {
        return;
    }
    if (!path || !path[0]) {
        buf[0] = '\0';
        return;
    }
    if (fafan_path_is_absolute(path)) {
        fafan_strlcpy(buf, path, buflen);
        return;
    }
    char *cwd = SDL_GetCurrentDirectory();
    if (!cwd) {
        fafan_strlcpy(buf, path, buflen);
        return;
    }
    fafan_path_join(cwd, path, buf, buflen);
    SDL_free(cwd);
}

bool fafan_touch_file(const char *path)
{
    if (!path || !path[0]) {
        return false;
    }
#if defined(_WIN32)
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wlen <= 0) {
        return false;
    }
    wchar_t *wpath = (wchar_t *)SDL_malloc((size_t)wlen * sizeof(wchar_t));
    if (!wpath) {
        return false;
    }
    bool ok = false;
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wlen) == wlen) {
        HANDLE handle = CreateFileW(
            wpath, FILE_WRITE_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (handle != INVALID_HANDLE_VALUE) {
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            ok = SetFileTime(handle, NULL, NULL, &now) != 0;
            CloseHandle(handle);
        }
    }
    SDL_free(wpath);
    return ok;
#else
    return utimensat(AT_FDCWD, path, NULL, 0) == 0;
#endif
}

const char *fafan_basename(const char *path)
{
    if (!path) {
        return "";
    }
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    const char *sep = slash;
    if (!sep || (backslash && backslash > sep)) {
        sep = backslash;
    }
    return sep ? sep + 1 : path;
}

static void format_time_impl(double seconds, char *buf, size_t buflen, bool fraction)
{
    if (!buf || buflen == 0) {
        return;
    }
    if (!fafan_isfinite(seconds) || seconds < 0.0) {
        seconds = 0.0;
    }

    long long total = (long long)seconds;
    int hours = (int)(total / 3600);
    int minutes = (int)((total % 3600) / 60);
    int secs = (int)(total % 60);
    int hundredths = (int)((seconds - (double)total) * 100.0 + 0.5);
    if (hundredths >= 100) {
        hundredths = 0;
        secs += 1;
        if (secs >= 60) {
            secs = 0;
            minutes += 1;
            if (minutes >= 60) {
                minutes = 0;
                hours += 1;
            }
        }
    }

    if (hours > 0) {
        if (fraction) {
            snprintf(buf, buflen, "%d:%02d:%02d.%02d", hours, minutes, secs, hundredths);
        } else {
            snprintf(buf, buflen, "%d:%02d:%02d", hours, minutes, secs);
        }
    } else {
        if (fraction) {
            snprintf(buf, buflen, "%d:%02d.%02d", minutes, secs, hundredths);
        } else {
            snprintf(buf, buflen, "%d:%02d", minutes, secs);
        }
    }
}

void fafan_format_time(double seconds, char *buf, size_t buflen)
{
    format_time_impl(seconds, buf, buflen, true);
}

void fafan_format_time_short(double seconds, char *buf, size_t buflen)
{
    format_time_impl(seconds, buf, buflen, false);
}

void fafan_strlcpy(char *dst, const char *src, size_t dstlen)
{
    if (!dst || dstlen == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = 0;
    while (src[n] && n + 1 < dstlen) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = '\0';
}

void fafan_ascii_sanitize(char *s)
{
    if (!s) {
        return;
    }
    for (unsigned char *p = (unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p >= 0x7F) {
            *p = '?';
        }
    }
}
