// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests of the demos on the fake kernel: gfxdemo, termdemo, jobdemo and
// pindemo. The test stands in for what the fake kernel does not have: a
// framebuffer (host memory), a screen manager with one screen on that memory,
// a clock that moves a fixed step per reading, threads that run to completion
// when created, and children that are only recorded. So every line the demos
// print is fixed and checked exactly.

#include "test.h"

#include <stdio.h>
#include <string.h>

#include "fake_syscall.h"

#define main gfxdemo_main
#include "../src/gfxdemo.c"
#undef main
#define main termdemo_main
#include "../src/termdemo.c"
#undef main
#define main jobdemo_main
#include "../src/jobdemo.c"
#undef main
#define main pindemo_main
#include "../src/pindemo.c"
#undef main

// The clock: koraos.h leaves uptime_us() to the host test.
static unsigned long clock_us, clock_step;

unsigned long uptime_us(void) {
    clock_us += clock_step;
    return clock_us;
}

// Threads start in libk's assembly stub on the target; here the kernel side
// below runs them itself.
void libk_thread_start(void) {
}

#define FB_WIDTH 16
#define FB_HEIGHT 8
#define FB_STRIDE 20  // wider than the picture: the padding must stay untouched
static unsigned framebuffer[FB_HEIGHT * FB_STRIDE];
static int have_framebuffer;
static unsigned cpus;

#define MAX_THREADS 32
static long thread_results[MAX_THREADS];
static int thread_cores[MAX_THREADS];
static unsigned threads, thread_limit;
static unsigned long thread_cost_us;

#define MAX_CHILDREN 8
static struct {
    char rounds[24];
    int flags;
} children[MAX_CHILDREN];
static unsigned spawned, reaped, kills;
static int spawn_fails_at;             // the child (0, 1, ...) that cannot start, or -1
static int reap_order[MAX_CHILDREN];   // which child each waitpid returns
static int reap_codes[MAX_CHILDREN];   // and its exit code

// The screen manager: one screen, copied to the framebuffer at each damage,
// as screens does. A wait for its signal finds Enter on the screen's port, a
// message of the manager's.
#define MANAGER_PORT 3
#define MANAGER_PID 2
#define SCREEN_BIT 9
#define FRAME_BIT 10
static int manager_runs, screen_damaged, screen_closed, events_replied, next_port;
static int next_bit = SCREEN_BIT;
static int screen_bit = SCREEN_BIT;  // the last screen's, which its port sets
static int event_port, events_waiting, manager_ended, manager_ended_later;
static int the_screen;  // the manager's name for it
static const unsigned *screen_pixels;
static unsigned screen_pitch;
static struct screen_events enter = {1, {{.type = INPUT_EVENT_KEY_DOWN, .keycode = KEY_ENTER}}};
static struct screen_request *last_request;
// gfxdemo's bars: frame signals until Enter (Escape) comes.
static int frames_watched, frames_left, pictures_red;
static unsigned long frame_count;
// gfxdemo's palette: an indexed screen and the palettes it sends.
static const unsigned char *screen_indexes;
static const unsigned *screen_palette_colours;
static unsigned indexed_width, indexed_height, palettes_sent, first_hue_seen, hue_moved;
static int bands_drawn, resized_indexed;
// gfxdemo's modes: the keys to type, one a wait ('E' is Escape), the shapes
// asked for and what the first picture has.
static const char *mode_keys;
static char shapes[64];
static int screens_open, most_open, mode_picture;

// VGA's 320x200: a frame, a circle round in pixels of 5:6, its colours below.
static int vga_picture(void) {
    const unsigned char *at = screen_indexes;
    unsigned pitch = screen_pitch;
    unsigned char ink = at[0];
    unsigned left = 1, top = 1;
    while (left < 160 && at[66 * pitch + left] != ink) {
        left++;
    }
    while (top < 66 && at[top * pitch + 160] != ink) {
        top++;
    }
    long across = (160 - (long)left) * 5, up = (66 - (long)top) * 6;
    return screen_palette_colours[ink] == 0x00ffffffu && at[199 * pitch + 319] == ink &&
           across > 300 && across - up < 12 && up - across < 12 && at[134 * pitch + 1] == 0 &&
           at[134 * pitch + 318] == 31 && at[198 * pitch + 1] == 224 &&
           at[198 * pitch + 318] == 255;
}

static void serve_screen(struct screen_request *r) {
    last_request = r;
    r->result = 0;
    switch (r->op) {
    case SCREEN_OPEN:
        if (r->indexes != NULL) {
            CHECK(r->pixels == NULL && r->palette != NULL && r->pitch >= (unsigned)r->width,
                  "an indexed screen brings indexes and a palette, no pixels");
            screen_indexes = r->indexes;
            screen_palette_colours = r->palette;
            indexed_width = (unsigned)r->width;
            indexed_height = (unsigned)r->height;
            screen_pitch = r->pitch;
            event_port = r->port;
            r->screen = &the_screen;
            r->id = 2;
            r->pid = MANAGER_PID;
            screens_open++;
            most_open = screens_open > most_open ? screens_open : most_open;
            break;
        }
        CHECK(r->width == FB_WIDTH && r->height == FB_HEIGHT && r->pixels != NULL &&
                  r->pitch >= FB_WIDTH * 4,
              "the program brings pixels of its own, as large as the display");
        screen_pixels = r->pixels;
        screen_pitch = r->pitch;
        event_port = r->port;
        r->screen = &the_screen;
        r->id = 2;
        r->pid = MANAGER_PID;
        break;
    case SCREEN_SHAPE:
        snprintf(shapes + strlen(shapes), sizeof(shapes) - strlen(shapes), "%d:%d ", r->width,
                 r->height);
        break;
    case SCREEN_DAMAGE:
        if (screen_indexes != NULL) {
            screen_damaged = r->x == 0 && r->y == 0 && r->width == (int)indexed_width &&
                             r->height == (int)indexed_height;
            if (indexed_width == 320 && indexed_height == 200) {
                mode_picture = vga_picture();
            }
            break;
        }
        pictures_red += screen_pixels[0] == 0x00ff0000u;
        screen_damaged = r->x == 0 && r->y == 0 && r->width == FB_WIDTH && r->height == FB_HEIGHT;
        for (int y = r->y; y < r->y + r->height; y++) {
            memcpy(framebuffer + y * FB_STRIDE + r->x,
                   (const char *)screen_pixels + (size_t)y * screen_pitch + (size_t)r->x * 4,
                   (size_t)r->width * 4);
        }
        break;
    case SCREEN_RESIZE:
        resized_indexed = r->indexes != NULL && r->pixels == NULL &&
                          r->pitch == (unsigned)r->width;
        screen_indexes = r->indexes;
        break;
    case SCREEN_PALETTE:
        if (palettes_sent++ == 0) {
            // Drawn before the first palette: diagonal bands in a black frame.
            const unsigned char *at = screen_indexes;
            unsigned pitch = screen_pitch;
            bands_drawn = indexed_width == 320 && indexed_height == 200 && at[0] == 0 && at[3 * pitch + 100] == 0 && at[10 * pitch + 10] == 11 &&
                          at[9 * pitch + 11] == 11 && at[10 * pitch + 12] == 12 &&
                          at[100 * pitch + 200] == 151 && at[199 * pitch + 319] == 0;
            first_hue_seen = screen_palette_colours[1];
        } else {
            hue_moved |= screen_palette_colours[1] != first_hue_seen;
        }
        break;
    case SCREEN_CLOSE:
        screen_closed = 1;
        screens_open--;
        break;
    default:
        r->result = -1;
    }
}

static long kernel(long number, long a0, long a1, long a2, long a3) {
    switch (number) {
    case SYS_PORT_FIND:
        return manager_runs && strcmp((const char *)a0, SCREENS_PORT) == 0 ? MANAGER_PORT : -1;
    case SYS_PORT_CREATE:
        return ++next_port;
    case SYS_SIG_ALLOC:
        return next_bit++;
    case SYS_DISPLAY_FRAMES:
        CHECK(a0 == -1 || a0 == FRAME_BIT, "frames have a signal of their own");
        frames_watched = a0 != -1;
        return 0;
    case SYS_DISPLAY_STATE:
        *(struct display_state *)a0 = (struct display_state){.frame = frame_count};
        return 0;
    case SYS_PORT_DELETE:
    case SYS_SIG_FREE:
        return 0;
    case SYS_PORT_SIGNAL:
        screen_bit = (int)a1;
        return 0;
    case SYS_SIG_ON_END:  // watching the manager
        CHECK(a0 == MANAGER_PID, "the program watches the manager");
        return manager_ended && a1 != -1 ? -1 : 0;
    case SYS_PORT_PUT:
        CHECK(a0 == MANAGER_PORT && a2 > MANAGER_PORT, "requests go to the manager");
        serve_screen((struct screen_request *)a1);
        return 0;
    case SYS_PORT_WAIT:
        // A reply's sender is the program that sent the request: itself.
        *(struct port_message *)a1 = (struct port_message){last_request, PORT_REPLY, 7};
        return 1;
    case SYS_PORT_GET:
        if (a0 != event_port || !events_waiting) {
            return 0;
        }
        events_waiting = 0;
        *(struct port_message *)a1 = (struct port_message){&enter, PORT_MESSAGE, MANAGER_PID};
        return 1;
    case SYS_PORT_REPLY:
        events_replied += (void *)a0 == &enter;
        return 0;
    case SYS_SIG_WAIT:
        CHECK(a0 == (SIG_MASK(screen_bit) | (frames_watched ? SIG_MASK(FRAME_BIT) : 0)),
              "it waits for its screen's keys, and the frames it watches");
        if (frames_watched && frames_left > 0) {
            frames_left--;
            frame_count++;
            return SIG_MASK(FRAME_BIT);
        }
        if (manager_ended_later) {
            manager_ended = 1;  // its end sets the screen's signal, with no keys
        } else {
            events_waiting = 1;
            if (mode_keys != NULL && *mode_keys != '\0') {
                char key = *mode_keys++;
                enter.events[0].keycode = key == 'E' ? KEY_ESCAPE : KEY_ENTER;
                enter.events[0].codepoint = key == 'E' ? 0 : (unsigned char)key;
            }
        }
        return SIG_MASK(screen_bit);
    case SYS_FB_INFO: {
        if (!have_framebuffer) {
            return -1;
        }
        struct fb_info *fb = (struct fb_info *)a0;
        fb->addr = (unsigned long)framebuffer;
        fb->width = FB_WIDTH;
        fb->height = FB_HEIGHT;
        fb->pitch = FB_STRIDE * 4;
        fb->bpp = 32;
        return 0;
    }
    case SYS_SYSINFO:
        memset((void *)a0, 0, sizeof(struct sysinfo));
        ((struct sysinfo *)a0)->cpus = cpus;
        return 0;
    case SYS_THREAD_NEW:
        if (threads == thread_limit) {
            return -1;
        }
        thread_cores[threads] = (int)a3;
        thread_results[threads] = ((thread_fn)a1)((void *)a2);
        clock_us += thread_cost_us;
        return 100 + (long)threads++;
    case SYS_THREAD_JOIN:
        *(long *)a1 = thread_results[a0 - 100];
        return 0;
    case SYS_SPAWN_FLAGS: {
        char *const *argv = (char *const *)a2;
        if ((int)spawned == spawn_fails_at) {
            return -1;
        }
        CHECK(strcmp((const char *)a0, "pindemo") == 0 && a1 == 3 && strcmp(argv[1], "-w") == 0,
              "a worker is pindemo -w <rounds>");
        strcpy(children[spawned].rounds, argv[2]);
        children[spawned].flags = (int)a3;
        return 50 + (long)spawned++;
    }
    case SYS_WAITPID:
        if (a0 == -1) {
            *(int *)a1 = reap_codes[reaped];
            return 50 + reap_order[reaped++];
        }
        return a0;
    case SYS_KILL:
        kills++;
        return 0;
    case SYS_GETPID:
        return 7;
    case SYS_TASK_INFO: {
        // Two tasks; this program's main thread is the second, on core 2.
        struct task_info *info = (struct task_info *)a1;
        if (a0 > 1) {
            return 0;
        }
        memset(info, 0, sizeof(*info));
        info->pid = info->tid = a0 == 0 ? 1 : 7;
        info->core = a0 == 0 ? 0 : 2;
        return 1;
    }
    default:
        return -1;
    }
}

static void reset(void) {
    fflush(stdout);
    fake_reset_console();
    fake_reset_files();
    fake_set_handler(kernel);
    memset(framebuffer, 0x55, sizeof(framebuffer));
    have_framebuffer = 0;
    cpus = 4;
    clock_us = 0;
    clock_step = 1000;
    threads = 0;
    thread_limit = MAX_THREADS;
    thread_cost_us = 0;
    spawned = reaped = kills = 0;
    spawn_fails_at = -1;
    manager_runs = screen_damaged = screen_closed = events_replied = 0;
    next_port = MANAGER_PORT;
    event_port = events_waiting = manager_ended = manager_ended_later = 0;
    next_bit = screen_bit = SCREEN_BIT;
    frames_watched = frames_left = pictures_red = 0;
    frame_count = 100;
    screen_indexes = NULL;
    screen_palette_colours = NULL;
    indexed_width = indexed_height = palettes_sent = first_hue_seen = hue_moved = 0;
    bands_drawn = resized_indexed = 0;
    mode_keys = NULL;
    shapes[0] = '\0';
    screens_open = most_open = mode_picture = 0;
}

// main returns here instead of going through exit(), so stdout is flushed by
// hand.
#define RUN(program, ...) start(program##_main, (char *[]){__VA_ARGS__, NULL})

static int start(int (*program)(int, char **), char **argv) {
    int argc = 0;
    while (argv[argc] != NULL) {
        argc++;
    }
    int status = program(argc, argv);
    fflush(stdout);
    return status;
}

static int printed(const char *text, const char *errors) {
    return strcmp(fake_output(1, NULL), text) == 0 && strcmp(fake_output(2, NULL), errors) == 0;
}

static unsigned pixel(unsigned x, unsigned y) {
    return framebuffer[y * FB_STRIDE + x];
}

static void test_gfxdemo(void) {
    reset();
    CHECK(RUN(gfxdemo, "gfxdemo") == 1 && printed("", "gfxdemo: no framebuffer\n"),
          "gfxdemo without a framebuffer");
    reset();
    have_framebuffer = 1;
    CHECK(RUN(gfxdemo, "gfxdemo") == 0 && printed("gfxdemo: painted 16x8\n", ""),
          "gfxdemo reports the size it painted");
    int gradient = 1, padding = 1;
    for (unsigned y = 0; y < FB_HEIGHT; y++) {
        for (unsigned x = 0; x < FB_WIDTH; x++) {
            gradient &= pixel(x, y) == (((x * 255 / FB_WIDTH) << 16) | ((y * 255 / FB_HEIGHT) << 8));
        }
        for (unsigned x = FB_WIDTH; x < FB_STRIDE; x++) {
            padding &= pixel(x, y) == 0x55555555u;
        }
    }
    CHECK(gradient, "red rises with x, green with y");
    CHECK(padding, "the row padding past the width is left alone");
    reset();
    have_framebuffer = 1;
    CHECK(RUN(gfxdemo, "gfxdemo", "blue") == 0 && pixel(0, 0) == 0xffu &&
              pixel(FB_WIDTH - 1, FB_HEIGHT - 1) == 0xffu,
          "a colour name fills the screen");
    reset();
    have_framebuffer = 1;
    CHECK(RUN(gfxdemo, "gfxdemo", "mauve") == 0 && pixel(0, 0) == 0 &&
              pixel(FB_WIDTH - 1, 0) == (FB_WIDTH - 1) * 255 / FB_WIDTH << 16,
          "an unknown name paints the gradient");

    // On a screen, gfxdemo ends with the manager, closing nothing it cannot.
    reset();
    manager_runs = have_framebuffer = manager_ended_later = 1;
    CHECK(RUN(gfxdemo, "gfxdemo") == 1 &&
              printed("gfxdemo: painted 16x8 on screen 2, Escape closes it\n", ""),
          "gfxdemo on a screen ends when the manager has ended");
    CHECK(screen_damaged && !screen_closed, "no request goes to a manager that has ended");

    // Its moving bars: a picture at every frame, whole ones.
    reset();
    manager_runs = have_framebuffer = 1;
    frames_left = 3;
    enter.events[0].keycode = KEY_ESCAPE;
    CHECK(RUN(gfxdemo, "gfxdemo", "bars") == 0 &&
              printed("gfxdemo: bars on screen 2, Escape closes it\n"
                      "gfxdemo: 3 pictures in 3 frames\n", ""),
          "three frames, three pictures, then Escape");
    CHECK(screen_damaged && pictures_red == 0 && screen_closed && !frames_watched,
          "no red is shown; the screen is closed and the frames no longer watched");
    int white = 0, black = 0;
    for (unsigned x = 0; x < FB_WIDTH; x++) {
        white += pixel(x, 0) == 0x00ffffffu && pixel(x, FB_HEIGHT - 1) == 0x00ffffffu;
        black += pixel(x, 0) == 0 && pixel(x, FB_HEIGHT - 1) == 0;
    }
    CHECK(white == 4 && black == 12, "a bar in four, whole from top to bottom (%d)", white);
    reset();
    manager_runs = have_framebuffer = 1;
    frames_left = 1000;
    clock_step = 100000;
    CHECK(RUN(gfxdemo, "gfxdemo", "bars", "1") == 0 && frames_left > 900 && screen_closed,
          "or for a number of seconds");
    enter.events[0].keycode = KEY_ENTER;
    reset();
    CHECK(RUN(gfxdemo, "gfxdemo", "bars") == 1 &&
              printed("", "gfxdemo: the bars need the screen manager\n"),
          "the bars need a screen");

    // Its palette: one picture on an indexed screen, a new palette a frame.
    reset();
    manager_runs = have_framebuffer = 1;
    frames_left = 3;
    enter.events[0].keycode = KEY_ESCAPE;
    CHECK(RUN(gfxdemo, "gfxdemo", "palette") == 0 &&
              printed("gfxdemo: palette on screen 2, Escape closes it\n"
                      "gfxdemo: 1 picture, 3 palettes in 3 frames\n", ""),
          "three frames, three palettes, then Escape");
    CHECK(indexed_width == 320 && indexed_height == 200 && !screen_damaged && screen_closed &&
              palettes_sent == 4 && hue_moved && first_hue_seen == 0x00ff0000u && bands_drawn,
          "a 320x200 indexed screen, its picture shown with its first palette, never damaged");
    enter.events[0].keycode = KEY_ENTER;
    reset();
    CHECK(RUN(gfxdemo, "gfxdemo", "palette") == 1 &&
              printed("", "gfxdemo: the palette needs the screen manager\n"),
          "the palette needs a screen");

    // The modes, from one of them on: square pixels and back, the next one
    // open before the last one closes.
    reset();
    manager_runs = have_framebuffer = 1;
    mode_keys = "xss E";
    CHECK(RUN(gfxdemo, "gfxdemo", "modes", "VGA") == 0 &&
              printed("gfxdemo: vga on screen 2: VGA, mode 13h, 320x200 in 256 colours, "
                      "pixels 5:6\n"
                      "gfxdemo: vga with square pixels\n"
                      "gfxdemo: vga with its own pixels\n"
                      "gfxdemo: vga-x on screen 2: VGA, mode X, 320x240 in 256 colours, "
                      "pixels 1:1\n", ""),
          "from VGA's 13h: S twice, Space, Escape; other keys do nothing");
    CHECK(strcmp(shapes, "5:6 1:1 5:6 1:1 ") == 0 && mode_picture && screen_damaged &&
              most_open == 2 && screens_open == 0,
          "the shapes asked for (%s), the picture, every screen closed", shapes);
    reset();
    manager_runs = have_framebuffer = 1;
    mode_keys = "               E";  // 15: round to the first
    CHECK(RUN(gfxdemo, "gfxdemo", "modes") == 0 && indexed_width == 320 &&
              indexed_height == 200 && strlen(shapes) > 60 - 4 && screens_open == 0,
          "all of them, and the first again");
    enter.events[0].keycode = KEY_ENTER;
    enter.events[0].codepoint = 0;
    reset();
    CHECK(RUN(gfxdemo, "gfxdemo", "modes", "hercules") == 1 &&
              printed("", "gfxdemo: no mode hercules; there are cga cga-hi ega ega-hi vga vga-x "
                          "vga-hi amiga amiga-hi c64 c64-multi spectrum bbc0 bbc1 bbc2\n"),
          "a name that is no mode's: the names there are");
    reset();
    CHECK(RUN(gfxdemo, "gfxdemo", "modes") == 1 &&
              printed("", "gfxdemo: the modes need the screen manager\n"),
          "the modes need a screen");
}

// libscreen's side of an indexed screen, as gfxdemo uses it: VGA's palette
// to begin with, colours changed in range only, a resize that stays indexed.
static void test_indexed_screen(void) {
    reset();
    manager_runs = 1;
    screen_t *s = screen_open_indexed("indexed", 64, 40);
    CHECK(s != NULL && s->pixels == NULL && s->indexes != NULL && s->pitch == 64 &&
              s->palette[0] == 0 && s->palette[15] == 0x00ffffffu &&
              s->palette[1] == 0x000000aau && s->indexes[64 * 40 - 1] == 0,
          "64x40, a byte a pixel, all 0, with VGA's palette");
    unsigned colours[8] = {0x00123456u, 0x00abcdefu};
    CHECK(screen_palette(s, 250, 7, colours) == -1 && screen_palette(s, 257, 0, colours) == -1 &&
              palettes_sent == 0,
          "colours past the palette's 256 are refused, nothing sent");
    CHECK(screen_palette(s, 255, 1, colours) == 0 && s->palette[255] == 0x00123456u &&
              palettes_sent == 1,
          "the last colour changed and the manager told");
    CHECK(screen_palette(s, 0, 2, colours + 1) == 0 && s->palette[0] == 0x00abcdefu &&
              s->palette[1] == 0 && screen_palette(s, 1, 255, s->palette) == 0 &&
              s->palette[1] == 0x00abcdefu && s->palette[16] == 0x00ffffffu &&
              s->palette[255] == 0,
          "colours from anywhere, the palette itself too, shifted by one");
    CHECK(screen_resize(s, 32, 20) == 0 && resized_indexed && s->indexes == screen_indexes &&
              s->pixels == NULL && s->pitch == 32 && s->palette[1] == 0x00abcdefu,
          "resized: new indexes, the palette kept");
    screen_close(s);
    reset();
    manager_runs = 1;
    s = screen_open_size("32-bit", 16, 8);
    CHECK(s != NULL && s->indexes == NULL && s->palette == NULL &&
              screen_palette(s, 0, 1, colours) == -1,
          "a 32-bit screen has no palette");
    screen_close(s);
}

static int termdemo_run(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return termdemo_main();
}
#define termdemo_main termdemo_run

static void test_termdemo(void) {
    reset();
    CHECK(RUN(termdemo, "termdemo") == 0 && strcmp(fake_output(2, NULL), "") == 0, "termdemo");
    size_t len;
    const unsigned char *bytes = (const unsigned char *)fake_output(1, &len);
    unsigned long long hash = 0xcbf29ce484222325ull;  // FNV-1a
    for (size_t i = 0; i < len; i++) {
        hash = (hash ^ bytes[i]) * 0x100000001b3ull;
    }
    // The stream of the original write()-per-piece version, which the screen
    // terminal is known to render (the QEMU smoke test takes a screenshot).
    CHECK(len == 4805 && hash == 0xd19acecfd99c2b70ull,
          "the escape sequence stream is byte for byte the original one (%zu bytes, hash %llx)",
          len, hash);
    static const char opening[] = "\x1b[2J\x1b[H\x1b[1;4mKoraOS terminal demo\x1b[0m\n";
    CHECK(memcmp(bytes, opening, sizeof(opening) - 1) == 0, "it starts by clearing the screen");
    CHECK(strstr((const char *)bytes, "\x1b[48;5;231m ") != NULL &&
              strstr((const char *)bytes, "\x1b[48;2;252;3;128m ") != NULL &&
              strstr((const char *)bytes, "\x1b" "7\x1b[1;100H") != NULL,
          "256-colour, 24-bit colour and cursor addressing sequences");
    CHECK(fake_writes(1) < 40, "in a few dozen writes, not one per piece (%u)", fake_writes(1));
}

static void test_jobdemo(void) {
    reset();
    thread_cost_us = 3000;
    CHECK(RUN(jobdemo, "jobdemo", "16") == 0, "jobdemo without a screen manager");
    // 1 job: 1 ms of clock + 3 ms of thread; 4 jobs one after the other: 13 ms.
    CHECK(printed("jobdemo: 640x480, 16 iterations: 1 core 4 ms, 4 cores 13 ms, speedup 0.30x\n",
                  ""),
          "the result line, with two decimals of speedup");
    CHECK(threads == 5 && thread_cores[0] == 0 && thread_cores[1] == 0 && thread_cores[2] == 1 &&
              thread_cores[3] == 2 && thread_cores[4] == 3,
          "one job on core 0, then one per core");
    CHECK(thread_results[0] > 0 &&
              thread_results[0] == thread_results[1] + thread_results[2] + thread_results[3] +
                                       thread_results[4],
          "the bands add up to the whole picture");
    CHECK(fake_writes(1) == 1, "the line goes out in one write");

    reset();
    cpus = 1;
    CHECK(RUN(jobdemo, "jobdemo", "16") == 0 &&
              printed("jobdemo: 640x480, 16 iterations: 1 core 1 ms, 1 core 1 ms, speedup 1.00x\n",
                      ""),
          "one core is not \"1 cores\"");

    reset();
    manager_runs = have_framebuffer = 1;
    cpus = 2;
    CHECK(RUN(jobdemo, "jobdemo", "64") == 0, "jobdemo on a screen");
    CHECK(printed("jobdemo: 16x8, 64 iterations: 1 core 1 ms, 2 cores 1 ms, speedup 1.00x, "
                  "press Enter\n",
                  ""),
          "it asks for Enter");
    CHECK(screen_damaged && screen_closed && events_replied == 1,
          "shows the whole picture, and closes its screen at Enter, its message replied");
    int painted = 0, padding = 1;
    for (unsigned y = 0; y < FB_HEIGHT; y++) {
        for (unsigned x = 0; x < FB_STRIDE; x++) {
            painted |= x < FB_WIDTH && pixel(x, y) != 0x55555555u && pixel(x, y) != 0;
            padding &= x < FB_WIDTH || pixel(x, y) == 0x55555555u;
        }
    }
    CHECK(painted && padding, "the picture is on its screen, inside its width");

    reset();
    thread_limit = 2;
    CHECK(RUN(jobdemo, "jobdemo", "16") == 1 && printed("", "jobdemo: FAILED to queue the jobs\n"),
          "a job that cannot start fails the demo");
    reset();
    CHECK(RUN(jobdemo, "jobdemo", "15") == 2 && RUN(jobdemo, "jobdemo", "4097") == 2 &&
              RUN(jobdemo, "jobdemo", "1x") == 2 && RUN(jobdemo, "jobdemo", "16", "16") == 2 &&
              threads == 0,
          "bad arguments start nothing");
    CHECK(printed("", "usage: jobdemo [iterations]   (16 to 4096, default 1024)\n"
                      "usage: jobdemo [iterations]   (16 to 4096, default 1024)\n"
                      "usage: jobdemo [iterations]   (16 to 4096, default 1024)\n"
                      "usage: jobdemo [iterations]   (16 to 4096, default 1024)\n"),
          "and print the usage on stderr");
}

static void reap(unsigned n, const int order[], const int codes[]) {
    for (unsigned i = 0; i < n; i++) {
        reap_order[i] = order[i];
        reap_codes[i] = codes[i];
    }
}

static void test_pindemo(void) {
    // Calibration reads the clock twice around 65536 rounds: 60 ms apart
    // here, so a 100 ms unit is 65536 * 100 / 60 = 109226 rounds.
    reset();
    clock_step = 60000;
    reap(2, (int[]){1, 0}, (int[]){3, 1});
    CHECK(RUN(pindemo, "pindemo", "2@1", "1") == 0, "pindemo with two workers");
    CHECK(spawned == 2 && strcmp(children[0].rounds, "218452") == 0 &&
              strcmp(children[1].rounds, "109226") == 0,
          "each worker gets its units as rounds");
    CHECK(children[0].flags == (SPAWN_NOWAIT | SPAWN_CORE(1)) && children[1].flags == SPAWN_NOWAIT,
          "in the background, pinned only when asked");
    CHECK(printed("pindemo: worker 2 (1 unit, cpu 3) done after 60 ms\n"
                  "pindemo: worker 1 (2 units, cpu 1 pinned) done after 120 ms\n"
                  "pindemo: 2 workers done in 180 ms\n",
                  ""),
          "one line per worker as it finishes, then the total");
    CHECK(fake_writes(1) == 3, "each line in one write");

    reset();
    clock_step = 60000;
    reap(2, (int[]){0, 1}, (int[]){2, EXIT_KILLED});
    CHECK(RUN(pindemo, "pindemo", "2@1", "1") == 1, "a worker on the wrong core fails the demo");
    CHECK(printed("pindemo: worker 1 (2 units, cpu 2 pinned) done after 60 ms\n"
                  "pindemo: worker 2 (1 unit, cpu ?) done after 120 ms\n",
                  "pindemo: FAILED, a worker ran on the wrong core\n"),
          "a killed worker has no core to report");

    reset();
    clock_step = 60000;
    spawn_fails_at = 1;
    CHECK(RUN(pindemo, "pindemo", "1", "1@9", "1") == 1 && spawned == 1 && kills == 1,
          "a worker that cannot start ends the ones already running");
    CHECK(printed("", "pindemo: cannot start worker 2 (no such core?)\n"), "and says which");

    reset();
    clock_step = 60000;
    reap(4, (int[]){0, 1, 2, 3}, (int[]){1, 2, 2, 2});
    CHECK(RUN(pindemo, "pindemo") == 0 && spawned == 4 &&
              children[0].flags == (SPAWN_NOWAIT | SPAWN_CORE(1)) &&
              children[3].flags == (SPAWN_NOWAIT | SPAWN_CORE(2)) &&
              strcmp(children[0].rounds, "655356") == 0,
          "the default on four cores: 6@1 2@2 2@2 2@2");
    reset();
    clock_step = 60000;
    cpus = 2;
    reap(4, (int[]){0, 1, 2, 3}, (int[]){0, 1, 0, 1});
    CHECK(RUN(pindemo, "pindemo") == 0 && spawned == 4 && children[0].flags == SPAWN_NOWAIT &&
              strcmp(children[0].rounds, "327678") == 0,
          "the default on two cores: 3 1 1 1, unpinned");

    reset();
    CHECK(RUN(pindemo, "pindemo", "0") == 2 && RUN(pindemo, "pindemo", "101") == 2 &&
              RUN(pindemo, "pindemo", "3@x") == 2 && RUN(pindemo, "pindemo", "x") == 2 &&
              spawned == 0,
          "bad specs are refused before anything starts");
    CHECK(printed("", "usage: pindemo [units[@core] ...]   (1 to 100 units of ~100 ms)\n"
                      "usage: pindemo [units[@core] ...]   (1 to 100 units of ~100 ms)\n"
                      "usage: pindemo [units[@core] ...]   (1 to 100 units of ~100 ms)\n"
                      "usage: pindemo [units[@core] ...]   (1 to 100 units of ~100 ms)\n"),
          "with the usage on stderr");
    reset();
    CHECK(RUN(pindemo, "pindemo", "1", "1", "1", "1", "1", "1", "1", "1", "1") == 2 &&
              printed("", "pindemo: at most 8 workers\n") && spawned == 0,
          "more than eight workers are refused");

    reset();
    CHECK(RUN(pindemo, "pindemo", "-w", "1000") == 2 && printed("", ""),
          "a worker prints nothing and exits with the core it ran on");
}

TEST_MAIN(test_gfxdemo, test_indexed_screen, test_termdemo, test_jobdemo, test_pindemo)
