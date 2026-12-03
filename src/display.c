/* display: the display's size, what the monitor says about itself, and the
 * size of the console's screen.
 *
 *   display         the framebuffer's size, the console's screen's, the
 *                   monitor (its maker, name and size, HDMI and audio) and
 *                   the modes it takes, the preferred one marked
 *   display edid    the monitor's EDID in hex, as the firmware gave it
 *   display WxH     a size of its own for the screen of the console this
 *                   runs on (KoraCLI's, newcon's), which the screen manager
 *                   scales to the display; the text stays
 *   display full    that screen as large as the display again
 *
 * The display's size is chosen at boot: on a Pi the firmware's (config.txt's
 * framebuffer_width and framebuffer_height, else the mode it drives the
 * monitor in), else 1024x768. It never changes while running: screens of
 * other sizes are scaled. QEMU and virt give no EDID.
 */
#include "libk/koraos.h"
#include "libscreen/edid.h"
#include "libscreen/screen.h"

/* Kept off the stack, a single 4 KB page for a program's main thread. */
static unsigned char edid[512];
static struct edid_info info;

static void show_mode(const struct edid_mode *m) {
    printf("  %ux%u%s %u Hz", m->width, m->height, m->interlaced ? "i" : "", m->refresh);
    if (m->flags & EDID_MODE_PREFERRED) {
        fputs(" (preferred)", stdout);
    } else if (m->flags & EDID_MODE_NATIVE) {
        fputs(" (native)", stdout);
    }
    putchar('\n');
}

static void show_screen(const struct con_size *size) {
    printf("screen: %dx%d, this console's, %dx%d characters\n", size->width, size->height,
           size->cols, size->rows);
}

static int show(void) {
    struct fb_info fb;
    if (fb_info(&fb) == 0 && fb.width != 0) {
        printf("display: %ux%u, %u bits a pixel\n", fb.width, fb.height, fb.bpp);
    } else {
        puts("display: none");
    }
    struct con_size size = {0, 0, 0, 0, 0};
    if (console_size(&size) == 0) {
        show_screen(&size);
    }
    long n = display_edid(edid, sizeof edid);
    if (n <= 0) {
        puts("monitor: no EDID (QEMU, virt, or no monitor at boot)");
        return 0;
    }
    if (n > (long)sizeof edid) {
        n = sizeof edid;
    }
    if (edid_decode(edid, (size_t)n, &info) != 0) {
        fprintf(stderr, "display: the monitor's EDID (%ld bytes) does not decode: see display edid\n",
                n);
        return 1;
    }
    printf("monitor: %s", info.vendor);
    if (info.name[0] != '\0') {
        printf(" %s", info.name);
    }
    printf(", EDID %u.%u", info.version, info.revision);
    if (info.width_cm != 0 && info.height_cm != 0) {
        printf(", %ux%u cm", info.width_cm, info.height_cm);
    }
    if (info.hdmi) {
        fputs(info.audio ? ", HDMI with audio" : ", HDMI", stdout);
    } else if (info.audio) {
        fputs(", audio", stdout);
    }
    putchar('\n');
    if (info.mode_count == 0) {
        puts("modes: none listed");
        return 0;
    }
    puts("modes:");
    for (int i = 0; i < info.mode_count; i++) {
        show_mode(&info.modes[i]);
    }
    return 0;
}

static int dump(void) {
    long n = display_edid(edid, sizeof edid);
    if (n <= 0) {
        fputs("display: no EDID (QEMU, virt, or no monitor at boot)\n", stderr);
        return 1;
    }
    if (n > (long)sizeof edid) {
        n = sizeof edid;
    }
    for (long i = 0; i < n; i++) {
        printf("%02x%c", edid[i], i % 16 == 15 || i + 1 == n ? '\n' : ' ');
    }
    return 0;
}

/* "WxH": 0, or -1 when it is not one. */
static int parse_size(const char *text, int *width, int *height) {
    char *end;
    unsigned long w = strtoul(text, &end, 10);
    if (end == text || (*end != 'x' && *end != 'X')) {
        return -1;
    }
    const char *rest = end + 1;
    unsigned long h = strtoul(rest, &end, 10);
    if (end == rest || *end != '\0' || w == 0 || h == 0 || w > 65535 || h > 65535) {
        return -1;
    }
    *width = (int)w;
    *height = (int)h;
    return 0;
}

static int resize(const char *arg) {
    int width, height;
    if (strcmp(arg, "full") == 0) {
        struct fb_info fb;
        if (fb_info(&fb) != 0 || fb.width == 0) {
            fputs("display: no display\n", stderr);
            return 1;
        }
        width = (int)fb.width;
        height = (int)fb.height;
    } else if (parse_size(arg, &width, &height) != 0) {
        fputs("usage: display [edid | WIDTHxHEIGHT | full]\n", stderr);
        return 1;
    }
    struct con_size size = {0, 0, 0, 0, 0};
    if (console_size(&size) != 0) {
        fputs("display: this console has no screen to size (run it on KoraCLI's or newcon's)\n",
              stderr);
        return 1;
    }
    size.width = width;
    size.height = height;
    if (console_size(&size) != 0) {
        fprintf(stderr,
                "display: %dx%d: not a size for this screen (from %dx%d to %dx%d, with room for "
                "its font), or no memory\n",
                width, height, SCREEN_MIN_SIZE, SCREEN_MIN_SIZE, SCREEN_MAX_WIDTH,
                SCREEN_MAX_HEIGHT);
        return 1;
    }
    show_screen(&size);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 1) {
        return show();
    }
    if (argc == 2 && strcmp(argv[1], "edid") == 0) {
        return dump();
    }
    if (argc == 2) {
        return resize(argv[1]);
    }
    fputs("usage: display [edid | WIDTHxHEIGHT | full]\n", stderr);
    return 1;
}
