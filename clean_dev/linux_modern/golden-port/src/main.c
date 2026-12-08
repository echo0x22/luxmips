#define _POSIX_C_SOURCE 200809L
#include "vfui.h"
#include "vfresources.h"
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t interrupted;
static void signal_handler(int signal_number) { (void)signal_number; interrupted = 1; }
static uint64_t milliseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static int script_line(struct vf_app *app, struct vf_display *display, char *line)
{
    line[strcspn(line, "\r\n")] = 0;
    if (!*line || *line == '#') return 0;
    if (!strcmp(line, "quit")) { app->running = 0; return 0; }
    if (!strncmp(line, "snapshot ", 9)) return vf_display_screenshot(display, line + 9);
    enum vf_action action = vf_input_name(line);
    if (action == VF_NONE) { fprintf(stderr, "Unknown input action: %s\n", line); return -1; }
    vf_app_action(app, action);
    vf_ui_render(app, display);
    return 0;
}

static void usage(FILE *out, const char *name)
{
    fprintf(out, "Usage: %s --headless|--fb PATH [options]\n"
        "  --media-root DIR     Local media root (default current directory)\n"
        "  --settings PATH      Preferences file (default ./vf320.settings)\n"
        "  --input PATH         Linux evdev input; may be repeated up to 8 times\n"
        "  --script PATH        Deterministic action lines, no shell execution\n"
        "  --screenshot PATH    Save final RGB PPM image\n"
        "  --font PATH          Load an extracted golden VFFONT1 text font\n"
        "  --flip-x / --flip-y  Explicit display orientation\n"
        "Actions: up down left right enter back home menu volume-up volume-down\n"
        "         mute power play stop next previous; snapshot PATH; quit\n", name);
}

int main(int argc, char **argv)
{
    const char *root = ".", *settings = "vf320.settings", *fb = NULL, *script = NULL, *screenshot = NULL;
    const char *font_path = NULL;
    struct vf_font *loaded_font = NULL;
    const char *inputs[8];
    size_t input_count = 0;
    int headless = 0, flip_x = 0, flip_y = 0, result = 0;
    static const struct option options[] = {
        {"headless", no_argument, NULL, 'H'}, {"fb", required_argument, NULL, 'f'},
        {"media-root", required_argument, NULL, 'r'}, {"settings", required_argument, NULL, 's'},
        {"input", required_argument, NULL, 'i'}, {"script", required_argument, NULL, 'a'},
        {"screenshot", required_argument, NULL, 'o'}, {"flip-x", no_argument, NULL, 'x'},
        {"font", required_argument, NULL, 'F'},
        {"flip-y", no_argument, NULL, 'y'}, {"help", no_argument, NULL, 'h'}, {NULL, 0, NULL, 0}
    };
    int option;
    while ((option = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (option) {
        case 'H': headless = 1; break;
        case 'f': fb = optarg; break;
        case 'r': root = optarg; break;
        case 's': settings = optarg; break;
        case 'i': if (input_count == 8) { fputs("At most 8 input paths\n", stderr); return 2; } inputs[input_count++] = optarg; break;
        case 'a': script = optarg; break;
        case 'o': screenshot = optarg; break;
        case 'F': font_path = optarg; break;
        case 'x': flip_x = 1; break;
        case 'y': flip_y = 1; break;
        case 'h': usage(stdout, argv[0]); return 0;
        default: usage(stderr, argv[0]); return 2;
        }
    }
    if ((!headless && !fb) || (headless && fb) || optind != argc || (script && input_count)) {
        usage(stderr, argv[0]); return 2;
    }
    struct vf_app *app = calloc(1, sizeof(*app));
    struct vf_display display;
    if (!app) return 1;
    lv_init();
    if (vf_app_init(app, root, settings)) { fprintf(stderr, "%s\n", app->message); free(app); return 1; }
    if (vf_display_open(&display, fb, flip_x, flip_y)) {
        fputs("Cannot initialize requested display\n", stderr); vf_app_close(app); free(app); return 1;
    }
    if (font_path) {
        char error[256];
        loaded_font = vf_font_load(font_path, error, sizeof(error));
        if (!loaded_font) {
            fprintf(stderr, "%s\n", error);
            vf_display_close(&display); vf_app_close(app); free(app); return 1;
        }
        vf_font_lvgl(loaded_font)->fallback = &lv_font_montserrat_20;
        display.content_font = vf_font_lvgl(loaded_font);
    }
    vf_ui_render(app, &display);
    if (script) {
        FILE *f = fopen(script, "r");
        if (!f) { perror("script"); result = 1; }
        else {
            char line[VF_PATH_MAX + 32];
            while (app->running && fgets(line, sizeof(line), f)) {
                if (!strchr(line, '\n') && !feof(f)) { result = 1; break; }
                if (script_line(app, &display, line)) { result = 1; break; }
            }
            if (ferror(f)) result = 1;
            fclose(f);
        }
    } else if (!headless || input_count) {
        struct pollfd events[9] = {{ .fd = STDIN_FILENO, .events = POLLIN }};
        for (size_t i = 0; i < input_count; i++) {
            events[i + 1].fd = open(inputs[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
            events[i + 1].events = POLLIN;
            if (events[i + 1].fd < 0) { perror(inputs[i]); result = 1; app->running = 0; }
        }
        signal(SIGINT, signal_handler); signal(SIGTERM, signal_handler);
        uint64_t last = milliseconds();
        char stdin_line[VF_PATH_MAX + 32];
        size_t stdin_length = 0;
        while (app->running && !interrupted) {
            uint64_t now = milliseconds();
            lv_tick_inc((uint32_t)(now - last)); last = now;
            uint32_t wait = lv_timer_handler();
            if (wait > 50) wait = 50;
            int ready = poll(events, (nfds_t)input_count + 1, (int)wait);
            if (ready < 0) { if (errno == EINTR) continue; result = 1; break; }
            for (size_t i = 0; i <= input_count; i++) {
                if (i == 0 && (events[i].revents & (POLLIN | POLLHUP))) {
                    char received[4096];
                    ssize_t count = read(events[i].fd, received, sizeof(received));
                    if (count > 0) {
                        for (ssize_t n = 0; n < count && app->running; n++) {
                            if (received[n] == '\n') {
                                stdin_line[stdin_length] = 0;
                                if (script_line(app, &display, stdin_line)) { result = 1; app->running = 0; }
                                stdin_length = 0;
                            } else if (stdin_length + 1 < sizeof(stdin_line)) stdin_line[stdin_length++] = received[n];
                            else { fputs("Input line too long\n", stderr); result = 1; app->running = 0; }
                        }
                    } else if (count == 0) {
                        if (stdin_length) {
                            stdin_line[stdin_length] = 0;
                            if (script_line(app, &display, stdin_line)) result = 1;
                            stdin_length = 0;
                        }
                        events[i].fd = -1;
                    } else if (errno != EINTR && errno != EAGAIN) { result = 1; events[i].fd = -1; }
                } else if (i && (events[i].revents & POLLIN)) {
                        struct input_event event;
                        while (read(events[i].fd, &event, sizeof(event)) == sizeof(event)) {
                            enum vf_action action = vf_input_action(event.type, event.code, event.value);
                            if (action != VF_NONE) { vf_app_action(app, action); vf_ui_render(app, &display); }
                        }
                }
                if ((events[i].revents & (POLLERR | POLLNVAL)) || (i && (events[i].revents & POLLHUP))) {
                    if (i && events[i].fd >= 0) close(events[i].fd);
                    events[i].fd = -1;
                }
            }
        }
        for (size_t i = 1; i <= input_count; i++) if (events[i].fd >= 0) close(events[i].fd);
    }
    if (vf_app_save(app)) { result = 1; vf_ui_render(app, &display); }
    if (screenshot && vf_display_screenshot(&display, screenshot)) { perror("screenshot"); result = 1; }
    vf_app_state(app);
    vf_display_close(&display);
    vf_font_free(loaded_font);
    vf_app_close(app);
    free(app);
#if LV_ENABLE_GC || !LV_MEM_CUSTOM
    lv_deinit();
#endif
    return result;
}
