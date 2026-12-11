#if defined(FAFAN_CONSOLE)
#define SDL_MAIN_HANDLED 1
#endif
#include <SDL3/SDL_main.h>

#include "app.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(const char *argv0)
{
    printf("fafan " FAFAN_VERSION " - drag & drop reference board for images and videos\n"
           "\n"
           "Usage: %s [options] [files or folders...]\n"
           "\n"
           "Options:\n"
           "  --test              run the automated sync/playback self test and exit\n"
           "  --screenshot PATH   save a BMP snapshot and exit after --frames frames\n"
           "  --frames N          frames to render before the screenshot (default 90)\n"
           "  --size WxH          initial window size (default 1400x880)\n"
           "  --fullscreen        start fullscreen\n"
           "  --version           print the version\n"
           "  --help              show this text\n"
           "\n"
           "Controls: space play/pause, left/right seek, S sync selected videos,\n"
           "F fit, H help. Drop files or folders anywhere in the window.\n",
           argv0);
}

static bool parse_size(const char *s, int *w, int *h)
{
    int pw = 0;
    int ph = 0;
    if (!s || sscanf(s, "%dx%d", &pw, &ph) != 2) {
        return false;
    }
    if (pw < 480 || ph < 360 || pw > 16384 || ph > 16384) {
        return false;
    }
    *w = pw;
    *h = ph;
    return true;
}

int main(int argc, char *argv[])
{
    bool test_mode = false;
    bool fullscreen = false;
    const char *screenshot = NULL;
    int width = 1400;
    int height = 880;
    int auto_frames = 90;

    const char **files = (const char **)SDL_calloc((size_t)argc, sizeof(char *));
    if (!files) {
        fprintf(stderr, "fafan: out of memory\n");
        return 1;
    }
    int file_count = 0;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(argv[0]);
            SDL_free(files);
            return 0;
        } else if (strcmp(arg, "--version") == 0) {
            printf("fafan " FAFAN_VERSION "\n");
            SDL_free(files);
            return 0;
        } else if (strcmp(arg, "--test") == 0) {
            test_mode = true;
        } else if (strcmp(arg, "--fullscreen") == 0) {
            fullscreen = true;
        } else if (strcmp(arg, "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(arg, "--frames") == 0 && i + 1 < argc) {
            auto_frames = atoi(argv[++i]);
            if (auto_frames < 1) {
                auto_frames = 1;
            }
        } else if (strcmp(arg, "--size") == 0 && i + 1 < argc) {
            if (!parse_size(argv[++i], &width, &height)) {
                fprintf(stderr, "fafan: invalid --size (expected WxH)\n");
                SDL_free(files);
                return 1;
            }
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "fafan: unknown option '%s' (try --help)\n", arg);
            SDL_free(files);
            return 1;
        } else {
            files[file_count++] = arg;
        }
    }

    SDL_SetHint(SDL_HINT_APP_NAME, "fafan");
    /* The default driver picks Wayland on Wayland boards and D3D on Windows.
       Users can still override with SDL_VIDEODRIVER. */

    App app;
    if (!app_init(&app, width, height, fullscreen)) {
        fprintf(stderr, "fafan: initialization failed: %s\n", SDL_GetError());
        app_shutdown(&app);
        SDL_free(files);
        return 1;
    }

    /* Best-effort background check; it never blocks startup or fails loudly.
       The self test must stay offline and deterministic. */
    if (!test_mode) {
        app_check_for_updates(&app);
    }

    if (test_mode || screenshot) {
        if (file_count > 0) {
            app_add_paths(&app, files, file_count, (float)app.win_w * 0.5f,
                          (float)app.win_h * 0.5f, false);
        }
    } else if (file_count > 0) {
        app_new_board(&app);
        app_add_paths(&app, files, file_count, (float)app.win_w * 0.5f,
                      (float)app.win_h * 0.5f, false);
    } else if (!app_open_latest_board(&app)) {
        app_new_board(&app);
    }
    app_update(&app);

    if (test_mode) {
        bool ok = app_run_selftest(&app, screenshot);
        printf("%s\n", app.test_summary);
        fflush(stdout);
        app_shutdown(&app);
        SDL_free(files);
        return ok ? 0 : 1;
    }

    int frames_done = 0;
    uint64_t frame_start = SDL_GetTicksNS();
    while (!app.quit) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            app_handle_event(&app, &event);
            if (app.quit) {
                break;
            }
        }
        if (app.quit) {
            break;
        }
        app_update(&app);
        app_render(&app);

        frames_done++;
        if (screenshot && frames_done >= auto_frames) {
            if (app_save_screenshot(&app, screenshot)) {
                printf("screenshot: %s\n", screenshot);
                fflush(stdout);
            } else {
                fprintf(stderr, "fafan: screenshot failed: %s\n", SDL_GetError());
            }
            break;
        }

        SDL_RenderPresent(app.renderer);

        uint64_t now = SDL_GetTicksNS();
        uint64_t target = 16666666;
        uint64_t elapsed = now - frame_start;
        if (elapsed < target) {
            SDL_DelayNS(target - elapsed);
        }
        frame_start = SDL_GetTicksNS();
    }

    app_shutdown(&app);
    SDL_free(files);
    return 0;
}
