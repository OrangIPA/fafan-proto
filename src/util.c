#include "util.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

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
