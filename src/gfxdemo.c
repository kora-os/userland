/* gfxdemo: draw straight into the framebuffer. With no argument it paints a
 * color gradient; given a color name (red/green/blue/white) it fills the screen
 * with that color. Demonstrates fb_info plus argv-driven behavior. Under the
 * screen manager (screens) it paints a screen of its own instead, and closes
 * it on Escape.
 *
 *   gfxdemo bars [SECONDS]
 *
 * moves white bars over black on its screen, a picture at every frame
 * (screen_frames), until Escape or for that long. Each is painted red first:
 * the display shows whole pictures only, so red, or a bar broken across its
 * height, is not seen, but for a moment when Meta+M brings the screen to front
 * in the middle of a picture.
 *
 *   gfxdemo palette [SECONDS]
 *
 * draws diagonal bands once on an indexed screen of 320x200 (VGA's mode 13h)
 * and then turns its palette at every frame, until Escape or for that long:
 * the bands move, the program drawing nothing more (screen_palette).
 */
#include "libk/koraos.h"
#include "libscreen/screen.h"

static unsigned int color_from_name(const char *name) {
    if (strcmp(name, "red") == 0) {
        return 0x00ff0000u;
    }
    if (strcmp(name, "green") == 0) {
        return 0x0000ff00u;
    }
    if (strcmp(name, "blue") == 0) {
        return 0x000000ffu;
    }
    if (strcmp(name, "white") == 0) {
        return 0x00ffffffu;
    }
    return 0;  // unknown -> gradient
}

/* Paint a width x height picture into rows of `pitch` bytes. */
static void paint(volatile unsigned int *pixels, unsigned int width, unsigned int height,
                  unsigned int pitch, unsigned int fill) {
    unsigned int stride = pitch / 4;
    for (unsigned int y = 0; y < height; y++) {
        for (unsigned int x = 0; x < width; x++) {
            unsigned int color;
            if (fill != 0) {
                color = fill;
            } else {
                // Gradient: red rises with x, green with y.
                unsigned int r = (x * 255) / width;
                unsigned int g = (y * 255) / height;
                color = (r << 16) | (g << 8);
            }
            pixels[y * stride + x] = color;
        }
    }
}

static unsigned long frame_now(void) {
    struct display_state state;
    return display_state(&state) == 0 ? state.frame : 0;
}

/* The bars' picture: each row the prepared one from a start that moves. */
static void paint_bars(screen_t *screen, const unsigned *row, unsigned start) {
    paint(screen->pixels, screen->width, screen->height, screen->pitch, 0x00ff0000u);
    for (unsigned y = 0; y < screen->height; y++) {
        memcpy((char *)screen->pixels + (size_t)y * screen->pitch, row + start,
               screen->width * sizeof(*row));
    }
}

static int bars(int seconds) {
    screen_t *screen = screen_open("gfxdemo bars");
    if (screen == NULL) {
        fputs("gfxdemo: the bars need the screen manager\n", stderr);
        return 1;
    }
    unsigned width = screen->width / 64 + 1, period = 4 * width;  /* a bar and the gap after it */
    unsigned *row = malloc((screen->width + period) * sizeof(*row));
    if (row == NULL || screen_frames(screen, 1) != 0) {
        fputs("gfxdemo: no memory or no signal for the bars\n", stderr);
        free(row);
        screen_close(screen);
        return 1;
    }
    for (unsigned x = 0; x < screen->width + period; x++) {
        row[x] = x % period < width ? 0x00ffffffu : 0;
    }
    printf("gfxdemo: bars on screen %d, Escape closes it\n", screen->id);
    fflush(stdout);
    unsigned long pictures = 0, first = frame_now(), start = uptime_us();
    int done = 0;
    while (!done) {
        unsigned got = sig_wait(screen_signal(screen) | screen_frame_signal(screen));
        struct input_event event;
        while (screen_event(screen, &event)) {
            done |= event.type == INPUT_EVENT_KEY_DOWN && event.keycode == KEY_ESCAPE;
        }
        done |= screen_gone(screen);
        done |= seconds > 0 && uptime_us() - start >= (unsigned long)seconds * 1000000;
        if (!done && (got & screen_frame_signal(screen))) {
            paint_bars(screen, row, period - 1 - pictures * 8 % period);
            screen_damage(screen, 0, 0, (int)screen->width, (int)screen->height);
            pictures++;
        }
    }
    unsigned long frames = frame_now() - first;
    screen_close(screen);
    free(row);
    printf("gfxdemo: %lu pictures in %lu frames\n", pictures, frames);
    return 0;
}

#define PALETTE_WIDTH 320
#define PALETTE_HEIGHT 200
#define HUES 255

/* The colour of hue i on a wheel of HUES, red to yellow, green, cyan, blue,
 * magenta and back. (Colour 0 stays VGA's black.) */
static unsigned hue(unsigned i) {
    unsigned h = i % HUES * 6 * 256 / HUES;  /* 6 sides of 256 steps */
    unsigned up = h % 256, down = 255 - up;
    switch (h / 256) {
    case 0: return 0x00ff0000u | up << 8;    /* red to yellow */
    case 1: return down << 16 | 0x0000ff00u; /* to green */
    case 2: return 0x0000ff00u | up;         /* to cyan */
    case 3: return down << 8 | 0x000000ffu;  /* to blue */
    case 4: return up << 16 | 0x000000ffu;   /* to magenta */
    default: return 0x00ff0000u | down;      /* back to red */
    }
}

static int palette_demo(int seconds) {
    screen_t *screen = screen_open_indexed("gfxdemo palette", PALETTE_WIDTH, PALETTE_HEIGHT);
    if (screen == NULL) {
        fputs("gfxdemo: the palette needs the screen manager\n", stderr);
        return 1;
    }
    if (screen_frames(screen, 1) != 0) {
        fputs("gfxdemo: no signal for the palette\n", stderr);
        screen_close(screen);
        return 1;
    }
    /* Diagonal bands of colours 1 to 255, a black frame of colour 0. */
    for (unsigned y = 0; y < screen->height; y++) {
        unsigned char *row = screen->indexes + (size_t)y * screen->pitch;
        for (unsigned x = 0; x < screen->width; x++) {
            int edge = x < 4 || y < 4 || x >= screen->width - 4 || y >= screen->height - 4;
            row[x] = edge ? 0 : (unsigned char)(1 + (x + y) / 2 % HUES);
        }
    }
    unsigned colours[HUES];
    for (unsigned i = 0; i < HUES; i++) {
        colours[i] = hue(i);
    }
    screen_palette(screen, 1, HUES, colours);  /* the whole screen shows, its picture too */
    printf("gfxdemo: palette on screen %d, Escape closes it\n", screen->id);
    fflush(stdout);
    unsigned long palettes = 0, first = frame_now(), start = uptime_us();
    int done = 0;
    while (!done) {
        unsigned got = sig_wait(screen_signal(screen) | screen_frame_signal(screen));
        struct input_event event;
        while (screen_event(screen, &event)) {
            done |= event.type == INPUT_EVENT_KEY_DOWN && event.keycode == KEY_ESCAPE;
        }
        done |= screen_gone(screen);
        done |= seconds > 0 && uptime_us() - start >= (unsigned long)seconds * 1000000;
        if (!done && (got & screen_frame_signal(screen))) {
            palettes++;
            for (unsigned i = 0; i < HUES; i++) {
                colours[i] = hue(i + palettes * 2);
            }
            screen_palette(screen, 1, HUES, colours);
        }
    }
    unsigned long frames = frame_now() - first;
    screen_close(screen);
    printf("gfxdemo: 1 picture, %lu palettes in %lu frames\n", palettes, frames);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "bars") == 0) {
        return bars(argc > 2 ? atoi(argv[2]) : 0);
    }
    if (argc > 1 && strcmp(argv[1], "palette") == 0) {
        return palette_demo(argc > 2 ? atoi(argv[2]) : 0);
    }
    unsigned int fill = (argc > 1) ? color_from_name(argv[1]) : 0;

    // Under the screen manager, on a screen of its own until Escape.
    screen_t *screen = screen_open("gfxdemo");
    if (screen != NULL) {
        paint(screen->pixels, screen->width, screen->height, screen->pitch, fill);
        screen_damage(screen, 0, 0, (int)screen->width, (int)screen->height);
        printf("gfxdemo: painted %ux%u on screen %d, Escape closes it\n", screen->width,
               screen->height, screen->id);
        fflush(stdout);
        for (;;) {
            sig_wait(screen_signal(screen));
            struct input_event event;
            while (screen_event(screen, &event)) {
                if (event.type == INPUT_EVENT_KEY_DOWN && event.keycode == KEY_ESCAPE) {
                    screen_close(screen);
                    return 0;
                }
            }
            if (screen_gone(screen)) {  /* the manager ended */
                screen_close(screen);
                return 1;
            }
        }
    }

    struct fb_info fb;
    if (fb_info(&fb) != 0) {
        fputs("gfxdemo: no framebuffer\n", stderr);
        return 1;
    }
    paint((volatile unsigned int *)fb.addr, fb.width, fb.height, fb.pitch, fill);
    printf("gfxdemo: painted %ux%u\n", fb.width, fb.height);
    return 0;
}
