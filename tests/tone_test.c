// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests of the tone tool (src/tone.c) on the fake kernel, which plays
// the sound device: sound_info's answer, and the frames sound_write is given
// kept to be looked at (or none: QEMU and virt). A write can stop short, as
// a break makes it.

#include "test.h"

#include <stdio.h>
#include <string.h>

#include "fake_syscall.h"

#define main tone_main
#include "../src/tone.c"
#undef main

#define MAX_FRAMES 48000

static int have_device;
static unsigned int outputs = SOUND_OUTPUT_JACK;
static long write_limit;  // frames sound_write takes in all before stopping short
static short played[MAX_FRAMES * 2];
static long played_frames;
static int writes;

static long kernel(long number, long a0, long a1, long a2, long a3) {
    (void)a2;
    (void)a3;
    switch (number) {
    case SYS_SOUND_INFO: {
        if (!have_device) {
            return -1;
        }
        struct sound_info *in = (struct sound_info *)a0;
        memset(in, 0, sizeof *in);
        in->rate = 48000;
        in->channels = 2;
        in->queue_frames = 4800;
        in->queued_frames = 1024;
        in->outputs = outputs;
        in->voices = 4;
        in->notes = 16;
        return 0;
    }
    case SYS_SOUND_WRITE: {
        if (!have_device) {
            return -1;
        }
        writes++;
        long n = a1;
        if (played_frames + n > write_limit) {
            n = write_limit - played_frames;
        }
        if (played_frames + n > MAX_FRAMES) {
            return -1;
        }
        memcpy(&played[played_frames * 2], (const void *)a0, (size_t)n * 4);
        played_frames += n;
        return n;
    }
    }
    return -1;
}

static int run(int argc, char *a1, char *a2) {
    char *argv[] = {"tone", a1, a2, NULL};
    fake_reset_console();
    fake_set_handler(kernel);
    played_frames = 0;
    writes = 0;
    int status = tone_main(argc, argv);
    fflush(stdout);
    fflush(stderr);
    return status;
}

static int printed(const char *out, const char *err) {
    const char *got = fake_output(1, NULL), *got_err = fake_output(2, NULL);
    if (strcmp(got, out) != 0 || strcmp(got_err, err) != 0) {
        test_printf("stdout:\n%s\nstderr:\n%s\n", got, got_err);
        return 0;
    }
    return 1;
}

// The frames are a square wave of `period` frames (even), high first, the
// same on both channels.
static int square(long frames, long period) {
    if (played_frames != frames) {
        test_printf("%ld frames played, not %ld\n", played_frames, frames);
        return 0;
    }
    for (long i = 0; i < frames; i++) {
        short want = i % period < period / 2 ? AMPLITUDE : -AMPLITUDE;
        if (played[2 * i] != want || played[2 * i + 1] != want) {
            test_printf("frame %ld: %d %d, not %d\n", i, played[2 * i], played[2 * i + 1], want);
            return 0;
        }
    }
    return 1;
}

static void tones(void) {
    have_device = 1;
    write_limit = MAX_FRAMES;
    CHECK(run(1, NULL, NULL) == 0 && printed("", ""), "tone");
    // 440 Hz is not a whole number of frames: count the edges instead.
    CHECK(played_frames == 24000 && writes == (24000 + BLOCK - 1) / BLOCK,
          "half a second, in blocks");
    int edges = 0;
    for (long i = 1; i < played_frames; i++) {
        edges += played[2 * i] != played[2 * i - 2];
    }
    CHECK(edges == 439 && played[0] == AMPLITUDE, "220 cycles");
    CHECK(run(3, "1000", "100") == 0 && square(4800, 48), "1000 Hz for 100 ms");
    CHECK(run(3, "12000", "1") == 0 && square(48, 4), "12000 Hz for 1 ms");
    CHECK(run(2, "8000", NULL) == 0 && square(24000, 6), "8000 Hz, half a second");
}

static void stops(void) {
    have_device = 1;
    write_limit = 1000;
    CHECK(run(3, "1000", "1000") == 1 && printed("", "") && played_frames == 1000,
          "a break stops it");
    write_limit = MAX_FRAMES;
    have_device = 0;
    CHECK(run(1, NULL, NULL) == 1 &&
              printed("", "tone: no sound device (QEMU and virt have none)\n") &&
              played_frames == 0,
          "no sound device");
    CHECK(run(2, "info", NULL) == 1 &&
              printed("", "tone: no sound device (QEMU and virt have none)\n"),
          "no device to show");
}

static void usage(void) {
    const char *u = "usage: tone [HZ [MS]] (20 to 20000 Hz, 1 to 60000 ms), or tone info\n";
    have_device = 1;
    CHECK(run(2, "19", NULL) == 2 && printed("", u), "too low");
    CHECK(run(2, "20001", NULL) == 2 && printed("", u), "too high");
    CHECK(run(3, "440", "0") == 2 && printed("", u), "no time");
    CHECK(run(3, "440", "60001") == 2 && printed("", u), "too long");
    CHECK(run(2, "a440", NULL) == 2 && printed("", u) && run(2, "", NULL) == 2 && printed("", u),
          "not a number");
    CHECK(played_frames == 0, "none played");
}

static void info_shown(void) {
    have_device = 1;
    CHECK(run(2, "info", NULL) == 0 &&
              printed("sound: 48000 Hz, 2 channels, 16-bit\n"
                      "queue: 4800 frames (100 ms), 1024 waiting\n"
                      "voices: 4, 16 notes queued on each\n"
                      "outputs: audio jack\n",
                      ""),
          "the device");
    outputs = SOUND_OUTPUT_JACK | SOUND_OUTPUT_HDMI;  // step 5j
    CHECK(run(2, "info", NULL) == 0 &&
              printed("sound: 48000 Hz, 2 channels, 16-bit\n"
                      "queue: 4800 frames (100 ms), 1024 waiting\n"
                      "voices: 4, 16 notes queued on each\n"
                      "outputs: audio jack HDMI\n",
                      ""),
          "the jack and HDMI");
    outputs = SOUND_OUTPUT_HDMI;
    CHECK(run(2, "info", NULL) == 0 && printed("sound: 48000 Hz, 2 channels, 16-bit\n"
                                               "queue: 4800 frames (100 ms), 1024 waiting\n"
                                               "voices: 4, 16 notes queued on each\n"
                                               "outputs: HDMI\n",
                                               ""),
          "HDMI alone");
    outputs = SOUND_OUTPUT_JACK;
}

TEST_MAIN(tones, stops, usage, info_shown)
