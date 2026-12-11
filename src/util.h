#ifndef FAFAN_UTIL_H
#define FAFAN_UTIL_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>

#ifndef ARRAY_LEN
#define ARRAY_LEN(a) ((int)(sizeof(a) / sizeof((a)[0])))
#endif

static inline float fafan_clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline double fafan_clampd(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int fafan_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float fafan_lerpf(float a, float b, float t)
{
    return a + (b - a) * t;
}

static inline bool fafan_isfinite(double v)
{
    return v == v && v > -1e308 && v < 1e308;
}

static inline uint64_t fafan_seconds_to_ns(double seconds)
{
    if (seconds <= 0.0) {
        return 0;
    }
    return (uint64_t)(seconds * (double)SDL_NS_PER_SECOND);
}

/* True if the path has one of the media extensions fafan knows about. */
bool fafan_has_media_extension(const char *path);

/* True if the path ends in .fafan (case-insensitive). */
bool fafan_has_board_extension(const char *path);

/* True if the path looks like an FFmpeg image2 pattern (frame.%04d.exr). */
bool fafan_path_is_sequence_pattern(const char *path);

/* Finds the lowest frame number matching an image sequence pattern. */
bool fafan_sequence_first_frame(const char *path, int *out_first);

/* Small path helpers used by board save/load. */
bool fafan_path_is_absolute(const char *path);
void fafan_path_dirname(const char *path, char *buf, size_t buflen);
void fafan_path_join(const char *dir, const char *name, char *buf, size_t buflen);
void fafan_path_absolute(const char *path, char *buf, size_t buflen);

/* Updates the file's modification time to now. Used to mark a board as the
   most recently used one when it is opened. */
bool fafan_touch_file(const char *path);

/* Pointer to the file name inside a path (never NULL). */
const char *fafan_basename(const char *path);

/* Format seconds as m:ss.cc, or h:mm:ss.cc for long media. */
void fafan_format_time(double seconds, char *buf, size_t buflen);

/* Format seconds as m:ss (no fractional part). */
void fafan_format_time_short(double seconds, char *buf, size_t buflen);

/* Copy at most dstlen-1 bytes and always NUL-terminate. */
void fafan_strlcpy(char *dst, const char *src, size_t dstlen);

/* Shorten a UTF-8 string in place by replacing non-ASCII bytes with '?'.
   The bitmap UI font is ASCII-only; paths themselves are untouched. */
void fafan_ascii_sanitize(char *s);

#endif
