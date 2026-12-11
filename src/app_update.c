#include "app_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The update check is deliberately hardcoded to this repository. GitHub's
   /releases/latest endpoint redirects to /releases/tag/vM.m.p, so a HEAD
   request is enough to learn the newest tagged version without the API
   (which is rate limited for unauthenticated clients). */
#define UPDATE_REPO_URL "https://github.com/OrangIPA/fafan-proto"
#define UPDATE_LATEST_URL UPDATE_REPO_URL "/releases/latest"
#define UPDATE_TAG_PREFIX UPDATE_REPO_URL "/releases/tag/"

/* ------------------------------------------------------------------------- */
/* Version parsing                                                            */
/* ------------------------------------------------------------------------- */

static bool update_parse_version(const char *text, int out[3])
{
    out[0] = 0;
    out[1] = 0;
    out[2] = 0;
    if (!text) {
        return false;
    }
    const char *p = text;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == 'v' || *p == 'V') {
        p++;
    }
    if (!isdigit((unsigned char)*p)) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        int v = 0;
        while (isdigit((unsigned char)*p)) {
            if (v < 100000000) {
                v = v * 10 + (*p - '0');
            }
            p++;
        }
        out[i] = v;
        if (*p != '.') {
            break;
        }
        p++;
    }
    return true;
}

bool fafan_version_is_newer(const char *candidate, const char *current)
{
    int c[3];
    int r[3];
    if (!update_parse_version(candidate, c) ||
        !update_parse_version(current, r)) {
        return false;
    }
    for (int i = 0; i < 3; i++) {
        if (c[i] != r[i]) {
            return c[i] > r[i];
        }
    }
    return false;
}

static bool update_parse_release_url(const char *url, char *version,
                                     size_t version_len, char *page,
                                     size_t page_len)
{
    if (!url) {
        return false;
    }
    size_t prefix_len = strlen(UPDATE_TAG_PREFIX);
    if (strncmp(url, UPDATE_TAG_PREFIX, prefix_len) != 0) {
        return false;
    }
    const char *tag = url + prefix_len;
    size_t tag_len = strcspn(tag, "/?#");
    if (tag_len == 0 || tag_len >= 64) {
        return false;
    }
    char tagbuf[64];
    memcpy(tagbuf, tag, tag_len);
    tagbuf[tag_len] = '\0';

    int parts[3];
    if (!update_parse_version(tagbuf, parts)) {
        return false;
    }
    const char *shown = tagbuf;
    if (*shown == 'v' || *shown == 'V') {
        shown++;
    }
    fafan_strlcpy(version, shown, version_len);

    char clean[512];
    SDL_snprintf(clean, sizeof(clean), "%.*s%.*s", (int)prefix_len,
                 UPDATE_TAG_PREFIX, (int)tag_len, tag);
    fafan_strlcpy(page, clean, page_len);
    return true;
}

/* ------------------------------------------------------------------------- */
/* HTTPS fetch: libcurl when it can be loaded, otherwise the curl CLI.       */
/* ------------------------------------------------------------------------- */

typedef void FafanCurl;
typedef int FafanCurlCode;
typedef int FafanCurlOption;
typedef int FafanCurlInfo;

#define FAFAN_CURL_GLOBAL_DEFAULT 3

/* Stable libcurl option/info numbers. Using these avoids a build dependency
   on libcurl development headers while the runtime library is used when
   present. */
enum {
    FAFAN_CURLOPT_URL = 10002,
    FAFAN_CURLOPT_FOLLOWLOCATION = 52,
    FAFAN_CURLOPT_MAXREDIRS = 68,
    FAFAN_CURLOPT_TIMEOUT = 13,
    FAFAN_CURLOPT_NOBODY = 44,
    FAFAN_CURLOPT_CONNECTTIMEOUT = 78,
    FAFAN_CURLOPT_NOSIGNAL = 99,
    FAFAN_CURLOPT_USERAGENT = 10018,
    FAFAN_CURLOPT_WRITEFUNCTION = 20011,
    FAFAN_CURLINFO_EFFECTIVE_URL = 1048577,
};

typedef struct FafanCurlApi {
    void *library;
    FafanCurlCode (*global_init)(long flags);
    void (*global_cleanup)(void);
    FafanCurl *(*easy_init)(void);
    FafanCurlCode (*easy_setopt)(FafanCurl *handle, FafanCurlOption option, ...);
    FafanCurlCode (*easy_perform)(FafanCurl *handle);
    FafanCurlCode (*easy_getinfo)(FafanCurl *handle, FafanCurlInfo info, ...);
    void (*easy_cleanup)(FafanCurl *handle);
} FafanCurlApi;

/* libcurl's global init is not thread safe, so the library is opened and
   initialised on the main thread before the check worker starts. The worker
   only creates easy handles from this prepared API. */
static FafanCurlApi g_update_curl;
static bool g_update_curl_ready;

static bool update_load_symbol(void *library, void *target, size_t target_size,
                               const char *name)
{
    void *symbol = SDL_LoadFunction(library, name);
    if (!symbol || target_size != sizeof(symbol)) {
        return false;
    }
    SDL_memcpy(target, &symbol, target_size);
    return true;
}

static bool update_curl_open(FafanCurlApi *api)
{
    static const char *const names[] = {
#if defined(_WIN32)
        "libcurl.dll", "libcurl-4.dll", "libcurl-x64.dll", "curl.dll",
#elif defined(__APPLE__)
        "/usr/lib/libcurl.4.dylib", "libcurl.4.dylib", "libcurl.dylib",
#else
        "libcurl.so.4", "libcurl.so", "libcurl-gnutls.so.4", "libcurl-nss.so.4",
#endif
    };
    SDL_zero(*api);
    for (int i = 0; i < ARRAY_LEN(names); i++) {
        void *library = SDL_LoadObject(names[i]);
        if (!library) {
            continue;
        }
        api->library = library;
        if (update_load_symbol(library, &api->global_init,
                               sizeof(api->global_init), "curl_global_init") &&
            update_load_symbol(library, &api->global_cleanup,
                               sizeof(api->global_cleanup), "curl_global_cleanup") &&
            update_load_symbol(library, &api->easy_init, sizeof(api->easy_init),
                               "curl_easy_init") &&
            update_load_symbol(library, &api->easy_setopt,
                               sizeof(api->easy_setopt), "curl_easy_setopt") &&
            update_load_symbol(library, &api->easy_perform,
                               sizeof(api->easy_perform), "curl_easy_perform") &&
            update_load_symbol(library, &api->easy_getinfo,
                               sizeof(api->easy_getinfo), "curl_easy_getinfo") &&
            update_load_symbol(library, &api->easy_cleanup,
                               sizeof(api->easy_cleanup), "curl_easy_cleanup")) {
            return true;
        }
        SDL_UnloadObject(library);
        SDL_zero(*api);
    }
    return false;
}

static size_t update_curl_discard(char *ptr, size_t size, size_t nmemb,
                                  void *userdata)
{
    (void)ptr;
    (void)userdata;
    return size * nmemb;
}

static bool update_fetch_libcurl(char *url, size_t url_len)
{
    if (!g_update_curl_ready) {
        return false;
    }

    bool ok = false;
    char *effective = NULL;
    FafanCurl *handle = g_update_curl.easy_init();
    if (handle) {
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_URL, UPDATE_LATEST_URL);
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_FOLLOWLOCATION, 1L);
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_MAXREDIRS, 5L);
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_NOBODY, 1L);
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_CONNECTTIMEOUT, 3L);
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_TIMEOUT, 6L);
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_NOSIGNAL, 1L);
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_USERAGENT,
                                  "fafan-update-check/" FAFAN_VERSION);
        g_update_curl.easy_setopt(handle, FAFAN_CURLOPT_WRITEFUNCTION,
                                  update_curl_discard);
        if (g_update_curl.easy_perform(handle) == 0 &&
            g_update_curl.easy_getinfo(handle, FAFAN_CURLINFO_EFFECTIVE_URL,
                                       &effective) == 0 &&
            effective && effective[0]) {
            fafan_strlcpy(url, effective, url_len);
            ok = true;
        }
        g_update_curl.easy_cleanup(handle);
    }
    return ok;
}

static void update_curl_prepare(void)
{
    if (g_update_curl_ready) {
        return;
    }
    FafanCurlApi api;
    if (!update_curl_open(&api)) {
        return;
    }
    if (api.global_init(FAFAN_CURL_GLOBAL_DEFAULT) != 0) {
        SDL_UnloadObject(api.library);
        return;
    }
    g_update_curl = api;
    g_update_curl_ready = true;
}

static void update_curl_release(void)
{
    if (g_update_curl_ready) {
        g_update_curl.global_cleanup();
        g_update_curl_ready = false;
    }
    if (g_update_curl.library) {
        SDL_UnloadObject(g_update_curl.library);
        SDL_zero(g_update_curl);
    }
}

static bool update_fetch_curl_cli(char *url, size_t url_len)
{
#if defined(_WIN32)
    const char *null_device = "NUL";
    char system_curl[512];
    system_curl[0] = '\0';
    const char *root = SDL_getenv("SystemRoot");
    if (root && root[0]) {
        SDL_snprintf(system_curl, sizeof(system_curl),
                     "%s\\System32\\curl.exe", root);
    }
    const char *const candidates[] = {system_curl, "curl.exe"};
#else
    const char *null_device = "/dev/null";
    const char *const candidates[] = {"/usr/bin/curl", "/usr/local/bin/curl",
                                      "/bin/curl", "curl"};
#endif

    for (int i = 0; i < ARRAY_LEN(candidates); i++) {
        if (!candidates[i][0]) {
            continue;
        }
        const char *args[] = {candidates[i], "-sSIL", "--max-time", "6",
                              "--connect-timeout", "3", "-o", null_device,
                              "-w", "%{url_effective}", UPDATE_LATEST_URL, NULL};
        SDL_PropertiesID props = SDL_CreateProperties();
        if (!props) {
            return false;
        }
        SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER,
                               (void *)args);
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER,
                              SDL_PROCESS_STDIO_APP);
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER,
                              SDL_PROCESS_STDIO_NULL);
        SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN,
                               true);
        SDL_Process *process = SDL_CreateProcessWithProperties(props);
        SDL_DestroyProperties(props);
        if (!process) {
            continue;
        }

        size_t size = 0;
        char *output = (char *)SDL_ReadProcess(process, &size, NULL);
        if (!output) {
            return false;
        }
        bool ok = size > 0;
        if (ok) {
            output[strcspn(output, "\r\n")] = '\0';
            if (output[0]) {
                fafan_strlcpy(url, output, url_len);
            } else {
                ok = false;
            }
        }
        SDL_free(output);
        return ok;
    }
    return false;
}

static bool update_fetch_latest(char *url, size_t url_len)
{
    if (g_update_curl_ready) {
        return update_fetch_libcurl(url, url_len);
    }
    return update_fetch_curl_cli(url, url_len);
}

/* ------------------------------------------------------------------------- */
/* Background worker                                                          */
/* ------------------------------------------------------------------------- */

static int SDLCALL update_thread_main(void *userdata)
{
    App *a = (App *)userdata;
    char url[512] = "";
    char version[32] = "";
    char page[512] = "";
    bool newer = false;

    if (update_fetch_latest(url, sizeof(url)) &&
        update_parse_release_url(url, version, sizeof(version), page,
                                 sizeof(page))) {
        newer = fafan_version_is_newer(version, FAFAN_VERSION);
        if (newer) {
            SDL_Log("fafan: update available: v%s", version);
        } else {
            SDL_Log("fafan: update check: latest release is v%s", version);
        }
    }

    if (a->update_mu) {
        SDL_LockMutex(a->update_mu);
        fafan_strlcpy(a->update_version, version, sizeof(a->update_version));
        fafan_strlcpy(a->update_url, page, sizeof(a->update_url));
        a->update_result_available = newer;
        a->update_result_ready = true;
        SDL_UnlockMutex(a->update_mu);
    }
    return 0;
}

void app_check_for_updates(App *a)
{
    if (!a || a->update_started) {
        return;
    }
    a->update_started = true;

    if (SDL_getenv("FAFAN_NO_UPDATE_CHECK")) {
        return;
    }

    /* QA hook, matching FAFAN_UI_HELP / FAFAN_UI_DROP: force the update state
       without waiting for a newer release. A value other than "1" is the
       version; FAFAN_UI_UPDATE_BUTTON shows only the floating button. */
    const char *fake = SDL_getenv("FAFAN_UI_UPDATE");
    if (fake) {
        const char *version = (fake[0] && strcmp(fake, "1") != 0) ? fake : "9.9.9";
        fafan_strlcpy(a->update_version, version, sizeof(a->update_version));
        fafan_strlcpy(a->update_url, UPDATE_LATEST_URL, sizeof(a->update_url));
        a->update_available = true;
        a->update_popup_open = SDL_getenv("FAFAN_UI_UPDATE_BUTTON") == NULL;
        return;
    }

    a->update_mu = SDL_CreateMutex();
    if (!a->update_mu) {
        return;
    }
    update_curl_prepare();
    a->update_thread =
        SDL_CreateThread(update_thread_main, "fafan-update", a);
    if (!a->update_thread) {
        update_curl_release();
        SDL_DestroyMutex(a->update_mu);
        a->update_mu = NULL;
    }
}

void app_update_poll(App *a)
{
    if (!a || a->update_consumed || !a->update_mu) {
        return;
    }
    bool ready = false;
    SDL_LockMutex(a->update_mu);
    ready = a->update_result_ready;
    if (ready) {
        a->update_available = a->update_result_available;
        if (!a->update_available) {
            a->update_version[0] = '\0';
            a->update_url[0] = '\0';
        }
    }
    SDL_UnlockMutex(a->update_mu);
    if (!ready) {
        return;
    }
    a->update_consumed = true;

    if (a->update_available && !a->board_rename_active &&
        !a->board_delete_active && !a->board_menu_open && !a->show_help &&
        a->drag == DRAG_NONE && !a->overlay_slider_drag && !a->drop_active) {
        a->update_popup_open = true;
    }
}

void app_update_shutdown(App *a)
{
    if (!a) {
        return;
    }
    if (a->update_thread) {
        SDL_WaitThread(a->update_thread, NULL);
        a->update_thread = NULL;
    }
    update_curl_release();
    if (a->update_mu) {
        SDL_DestroyMutex(a->update_mu);
        a->update_mu = NULL;
    }
}

/* ------------------------------------------------------------------------- */
/* Popup / floating button                                                    */
/* ------------------------------------------------------------------------- */

void app_update_button_label(const App *a, char *buf, size_t buflen)
{
    if (!buf || buflen == 0) {
        return;
    }
    if (a && a->update_version[0]) {
        SDL_snprintf(buf, buflen, "Update v%s", a->update_version);
    } else {
        fafan_strlcpy(buf, "Update available", buflen);
    }
}

void app_update_button_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    char label[64];
    app_update_button_label(a, label, sizeof(label));
    float w = (float)font_width(a->font_ui, label) + 28.0f;
    if (w < 150.0f) {
        w = 150.0f;
    }
    if (w > (float)a->win_w - 32.0f) {
        w = (float)a->win_w - 32.0f;
    }
    if (w < 60.0f) {
        w = 60.0f;
    }
    out->x = (float)a->win_w - 16.0f - w;
    out->y = (float)a->win_h - 30.0f - 12.0f - 34.0f;
    out->w = w;
    out->h = 34.0f;
}

void app_update_dialog_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    float w = fminf(560.0f, (float)a->win_w - 40.0f);
    if (w < 320.0f) {
        w = (float)a->win_w - 20.0f;
    }
    if (w < 240.0f) {
        w = 240.0f;
    }
    float h = fminf(224.0f, (float)a->win_h - 40.0f);
    if (h < 190.0f) {
        h = 190.0f;
    }
    out->x = (float)a->win_w * 0.5f - w * 0.5f;
    out->y = (float)a->win_h * 0.5f - h * 0.5f;
    out->w = w;
    out->h = h;
}

void app_update_download_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect dialog;
    app_update_dialog_rect(a, &dialog);
    float h = 32.0f;
    float w = fminf(110.0f, (dialog.w - 60.0f) * 0.5f);
    if (w < 60.0f) {
        w = 60.0f;
    }
    out->x = dialog.x + dialog.w - 20.0f - w;
    out->y = dialog.y + dialog.h - 20.0f - h;
    out->w = w;
    out->h = h;
}

void app_update_later_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect download;
    app_update_download_rect(a, &download);
    out->x = download.x - 8.0f - download.w;
    out->y = download.y;
    out->w = download.w;
    out->h = download.h;
}

void app_update_open_release_page(App *a)
{
    if (!a) {
        return;
    }
    const char *url = a->update_url[0] ? a->update_url : UPDATE_LATEST_URL;
    if (!SDL_OpenURL(url)) {
        app_toast(a, "Could not open release page: %s", SDL_GetError());
    }
    a->update_popup_open = false;
}

void app_update_dialog_click(App *a, float mx, float my)
{
    SDL_FRect download;
    SDL_FRect later;
    app_update_download_rect(a, &download);
    app_update_later_rect(a, &later);
    if (app_point_in_rect(mx, my, &download)) {
        app_update_open_release_page(a);
        return;
    }
    if (app_point_in_rect(mx, my, &later)) {
        a->update_popup_open = false;
    }
}

bool app_update_popup_key(App *a, SDL_Keycode key, bool repeat)
{
    if (!a || !a->update_popup_open) {
        return false;
    }
    if (!repeat) {
        if (key == SDLK_ESCAPE) {
            a->update_popup_open = false;
        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            app_update_open_release_page(a);
        }
    }
    return true;
}
