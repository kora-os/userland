/* display: the display's size and what the monitor says about itself.
 *
 *   display         the framebuffer's size, the monitor (its maker, name and
 *                   size, HDMI and audio) and the modes it takes, the
 *                   preferred one marked
 *   display edid    the monitor's EDID in hex, as the firmware gave it
 *
 * The size is chosen at boot: on a Pi the firmware's (config.txt's
 * framebuffer_width and framebuffer_height, else the mode it drives the
 * monitor in), else 1024x768. QEMU and virt give no EDID.
 */
#include "libk/koraos.h"
#include "libscreen/edid.h"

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

static int show(void) {
    struct fb_info fb;
    if (fb_info(&fb) == 0 && fb.width != 0) {
        printf("display: %ux%u, %u bits a pixel\n", fb.width, fb.height, fb.bpp);
    } else {
        puts("display: none");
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

int main(int argc, char **argv) {
    if (argc == 1) {
        return show();
    }
    if (argc == 2 && strcmp(argv[1], "edid") == 0) {
        return dump();
    }
    fputs("usage: display [edid]\n", stderr);
    return 1;
}
