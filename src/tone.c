/* tone: a square wave on the sound device: the Pi's audio jack, and HDMI
 * when the display takes sound.
 *
 *   tone             440 Hz for half a second
 *   tone HZ [MS]     HZ (20 to 20000) for MS milliseconds (500 unless
 *                    given, 60000 at most)
 *   tone info        the device: its rate, its queue, its voices and its
 *                    outputs
 *
 * The wave is a quarter of the full scale, on both channels. tone returns
 * once its last frames are queued, which play out for up to the queue's
 * length (100 ms) after it. QEMU and virt have no sound device: tone says
 * so and fails.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libk/koraos.h"

#define AMPLITUDE 8192
#define BLOCK 256 /* frames written at a time */

/* Kept off the stack, a single 4 KB page for a program's main thread. */
static short block[BLOCK * 2];

static int number(const char *text, unsigned long low, unsigned long high, unsigned long *out) {
    char *end;
    unsigned long n = strtoul(text, &end, 10);
    if (*text == '\0' || *end != '\0' || n < low || n > high) {
        return -1;
    }
    *out = n;
    return 0;
}

static int no_device(void) {
    fputs("tone: no sound device (QEMU and virt have none)\n", stderr);
    return 1;
}

static int info(void) {
    struct sound_info in;
    if (sound_info(&in) != 0) {
        return no_device();
    }
    printf("sound: %u Hz, %u channels, 16-bit\n", in.rate, in.channels);
    printf("queue: %u frames (%u ms), %u waiting\n", in.queue_frames,
           in.queue_frames * 1000 / in.rate, in.queued_frames);
    printf("voices: %u, %u notes queued on each\n", in.voices, in.notes);
    printf("outputs:%s%s%s\n", in.outputs & SOUND_OUTPUT_JACK ? " audio jack" : "",
           in.outputs & SOUND_OUTPUT_HDMI ? " HDMI" : "", in.outputs == 0 ? " none" : "");
    return 0;
}

static int play(unsigned long hz, unsigned long ms) {
    struct sound_info in;
    if (sound_info(&in) != 0) {
        return no_device();
    }
    /* The phase is a fraction of a cycle in 32 bits: high in its first half.
     * The step is rounded up, so a half period of whole frames is exact. */
    unsigned int step =
        (unsigned int)((((unsigned long long)hz << 32) + in.rate - 1) / in.rate);
    unsigned int phase = 0;
    unsigned long frames = (unsigned long)in.rate * ms / 1000;
    while (frames > 0) {
        unsigned long n = frames < BLOCK ? frames : BLOCK;
        for (unsigned long i = 0; i < n; i++) {
            short v = phase < 0x80000000u ? AMPLITUDE : -AMPLITUDE;
            block[2 * i] = v;
            block[2 * i + 1] = v;
            phase += step;
        }
        long done = sound_write(block, n);
        if (done < 0) {
            return no_device();
        }
        if ((unsigned long)done < n) {
            return 1; /* a break */
        }
        frames -= n;
    }
    return 0;
}

int main(int argc, char **argv) {
    unsigned long hz = 440, ms = 500;
    if (argc == 2 && strcmp(argv[1], "info") == 0) {
        return info();
    }
    if (argc > 3 || (argc > 1 && number(argv[1], 20, 20000, &hz) != 0) ||
        (argc > 2 && number(argv[2], 1, 60000, &ms) != 0)) {
        fputs("usage: tone [HZ [MS]] (20 to 20000 Hz, 1 to 60000 ms), or tone info\n", stderr);
        return 2;
    }
    return play(hz, ms);
}
