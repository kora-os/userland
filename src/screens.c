/* screens: the screen manager, Amiga style (project_doc/console-plan.md).
 *
 *   screens program [args] [+ program [args]]...
 *
 * Starts the programs and serves screens to any program that opens one (libscreen,
 * <libscreen/screen.h>): pixel buffers in the program's memory, which screens
 * only reads, as large as the display or of a size of their own. The one in
 * front is copied to the display as its program reports what changed,
 * scaled to it: its aspect kept, centred between black bands, by a whole
 * factor when it fits twice or more, otherwise by what fills the display
 * (nearest neighbour), and gets the keys, as messages from screens'
 * memory on the screen's port. So neither side writes into the other's
 * memory, and either may end, crashed or not. Meta+M (Command or the Windows key) brings the next screen
 * to front; a newly opened screen comes to front by itself. A screen's keys
 * may go to another screen's program instead (SCREEN_KEYS), as KoraCLI's
 * canvas sends them to KoraCLI's console, and a key may then bring that
 * screen to front. An indexed screen's pixels are colour numbers, a byte
 * each, which screens looks up in the screen's palette (the program's memory
 * too) as it copies them; a new palette (SCREEN_PALETTE) copies the whole
 * screen again. A screen's pixels may have a shape other than square
 * (SCREEN_SHAPE), as a VGA's 320x200 had on a 4:3 monitor.
 *
 * The display has two buffers, and screens never draws a picture into the one
 * shown: it copies what changed into the other and flips, which shows it from
 * the next frame on (display_flip). A program whose picture comes before the
 * display shows the last one waits for its reply until then, so it draws a
 * picture a frame at most, and its pixels are read only while it waits: never
 * half drawn. Only a screen brought to front (Meta+M, or the one before it
 * closed) is copied as it is, whatever its program is doing: one that was
 * drawing may show half a picture until its next one. Each buffer has its own
 * list of what it lacks, as what changed has to reach both. On a display with
 * one buffer, screens draws into it.
 *
 * screens keeps the mouse pointer: it draws it over the front screen, hides
 * it while keys are typed and shows it again when the mouse moves or a
 * button changes. The front screen's program gets the mouse's events with
 * the pointer's position on its screen.
 *
 * While a screen is open, screens holds the display and the keyboard, taken
 * from the kernel's console; with none, the console has them back, so a
 * program that opens no screen works as it would without screens. A program
 * may also borrow them (screens_borrow): screens gives them back to the
 * console until the program returns them or ends, so it can claim them
 * itself, as a program that drives the hardware does without screens.
 * A screen closes when its program closes it or ends, crashed or not. When
 * the last screen has closed, the programs it started have ended and nothing
 * is lent, screens ends. It reports what it does on its stdout, the kernel
 * console, which shows it then.
 */
#include "libk/koraos.h"
#include "libscreen/screen.h"

#define MAX_SCREENS 16
#define MAX_PROGRAMS 8
#define BLACK 0x00000000u
#define SCREEN_PENDING 256      /* events waiting for a screen's program: a power of two */
#define MAX_BATCHES (2 * MAX_SCREENS)

/* A screen, the manager's own record of it; programs name it by its address. */
struct screen {
    int id;                 /* 1, 2, ... in the order they were opened */
    int owner;              /* the pid of the program that opened it */
    int port;               /* the program's port its events go to */
    unsigned width, height;
    unsigned pitch;         /* bytes a row */
    const unsigned *pixels; /* the program's memory: only read */
    const unsigned char *indexes;  /* or an indexed screen's, a byte a pixel */
    const unsigned *palette;       /* and the colours they show */
    unsigned pixel_width, pixel_height;  /* a pixel's shape: 1, 1 is square */
    /* Where it shows on the display, scaled (fit()): the rest is bands. */
    int view_x, view_y, view_width, view_height;
    char title[SCREEN_TITLE_MAX];
    /* Events not sent yet, oldest first; more are dropped and counted. */
    struct input_event pending[SCREEN_PENDING];
    unsigned head, tail;
    unsigned lost;
    int last_moved;         /* pending[head - 1] is a move alone: the next one replaces it */
    struct batch *out;      /* the message the program has, or NULL */
    /* SCREEN_KEYS: the screen whose program gets this one's keys, or NULL
     * for its own; with keys_front, a key pressed brings that one to front. */
    struct screen *keys_to;
    int keys_front;
    int watch_focus;
};

/* A message of events. It stays the manager's until the program replies (or
 * the kernel returns it), even after its screen has closed. */
struct batch {
    struct screen_events events;  /* first: the message's address */
    struct screen *screen;        /* whose, or NULL once that screen closed */
    int busy;
};
static struct batch batches[MAX_BATCHES];
static int reply_port;      /* the batches come back here */

static struct fb_info display;
static struct screen *screens[MAX_SCREENS];  /* in the order they were opened */
static int screen_count;
static struct screen *front;
static int next_id = 1;
static int end_bit;          /* set when a screen's program ends */
static int input_bit;        /* set when a key event is queued for us */
static int holding;          /* the display and the keyboard are ours */
static int meta_m_held;      /* an M swallowed as Meta+M: swallow its key up */
static int frame_bit;        /* set at every frame while `watching` */
static int watching;
static int lent_to;          /* the pid the display and the keyboard are lent to */
static int reclaim_failed;   /* taking them back failed, and was reported */

static int programs[MAX_PROGRAMS];  /* the children still running */
static int program_count;

/* The pointer: its hot spot on the display, and whether it is shown. */
static int pointer_x, pointer_y;
static int pointer_shown;
static unsigned char pointer_buttons;

#define POINTER_WIDTH 12
#define POINTER_HEIGHT 19
#define POINTER_EDGE 0x00000000u  /* X */
#define POINTER_FILL 0x00FFFFFFu  /* . */
/* An arrow, its hot spot the top left corner; ' ' shows the screen. */
static const char pointer_shape[POINTER_HEIGHT][POINTER_WIDTH + 1] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X........X  ",
    "X.........X ",
    "X......XXXXX",
    "X...X..X    ",
    "X..XX..X    ",
    "X.X  X..X   ",
    "XX   X..X   ",
    "X     X..X  ",
    "      X..X  ",
    "       XX   ",
};

/* A rectangle of the display. */
struct rect {
    int x, y, width, height;
};

/* The display's buffers (one or two), the pictures of the front screen that
 * the display shows in turn. */
#define STALE_MAX 8
struct buffer {
    unsigned *pixels;
    /* What changed on the front screen and is not in this buffer yet. */
    struct rect stale[STALE_MAX];
    int stale_count;
    /* The pointer, where it is drawn (when it is), and the pixels under it. */
    int pointer_drawn, drawn_x, drawn_y;
    unsigned under[POINTER_HEIGHT][POINTER_WIDTH];
};
static struct buffer buffers[2];
static int buffer_count;
static int showing;     /* the buffer the display shows, from the next frame on when `flipping` */
static int flipping;    /* the other one may still be on the display */

/* Requests replied to once what they changed is copied. */
#define MAX_WAITING (2 * MAX_SCREENS)
static void *waiting[MAX_WAITING];
static int waiting_count;

/* --- The display --------------------------------------------------------------- */

/* Whole blocks of the display's pixels, `*across` by `*down`, for a screen
 * whose pixels are not square: the largest that have their shape, to a
 * sixteenth, if the screen is then more than two thirds as tall as `tallest`,
 * what it could be. 0 when there are none. */
static int whole_blocks(const struct screen *s, unsigned long tallest, unsigned long *across,
                        unsigned long *down) {
    unsigned long pw = s->pixel_width, ph = s->pixel_height;
    for (unsigned long y = display.height / s->height; y * s->height * 3 > tallest * 2;
         y--) {
        unsigned long x = (y * pw + ph / 2) / ph;
        if (x * s->width > display.width) {
            x = display.width / s->width;
        }
        unsigned long have = x * ph, want = y * pw;
        unsigned long off = have > want ? have - want : want - have;
        if (x > 0 && off * 16 <= want) {
            *across = x;
            *down = y;
            return 1;
        }
    }
    return 0;
}

/* Where a screen shows on the display, centred, its aspect (its size by its
 * pixels' shape) kept: scaled by the largest whole factor when that is 2 or
 * more, or by whole blocks of its pixels' shape, otherwise to fill the
 * display's width or height (larger or smaller). */
static void fit(struct screen *screen) {
    unsigned long w = (unsigned long)screen->width * screen->pixel_width;
    unsigned long h = (unsigned long)screen->height * screen->pixel_height;
    unsigned long dw = display.width, dh = display.height;
    unsigned long k = dw / w < dh / h ? dw / w : dh / h;
    int square = screen->pixel_width == screen->pixel_height;
    unsigned long fill_w, fill_h, x, y;
    if (w * dh <= h * dw) {  /* as tall as the display */
        fill_w = (w * dh + h / 2) / h;
        fill_h = dh;
    } else {                 /* as wide */
        fill_w = dw;
        fill_h = (h * dw + w / 2) / w;
    }
    if (square && k >= 2) {
        w *= k;
        h *= k;
    } else if (!square && whole_blocks(screen, fill_h, &x, &y)) {
        w = x * screen->width;
        h = y * screen->height;
    } else {
        w = fill_w;
        h = fill_h;
    }
    screen->view_width = w > 0 ? (int)w : 1;
    screen->view_height = h > 0 ? (int)h : 1;
    screen->view_x = ((int)dw - screen->view_width) / 2;
    screen->view_y = ((int)dh - screen->view_height) / 2;
}

/* Whether the screen shows pixel for pixel. */
static int unscaled(const struct screen *screen) {
    return screen->view_width == (int)screen->width && screen->view_height == (int)screen->height;
}

/* The screen's column for each column of its view, for the front screen. */
static unsigned columns[SCREEN_MAX_WIDTH];
static const struct screen *columns_for;

static void map_columns(const struct screen *screen) {
    for (int i = 0; i < screen->view_width && i < SCREEN_MAX_WIDTH; i++) {
        columns[i] = (unsigned)((unsigned long)i * screen->width / (unsigned long)screen->view_width);
    }
    columns_for = screen;
}

/* Copy a rectangle of the display into a buffer: the front screen where its
 * view is, scaled, black on the bands. */
static void show(struct buffer *b, const struct rect *r) {
    int x = r->x, y = r->y, width = r->width, height = r->height;
    const struct screen *s = front;
    if (columns_for != s) {
        map_columns(s);
    }
    int left = x > s->view_x ? x : s->view_x;  /* the part of each row on the view */
    int right = x + width < s->view_x + s->view_width ? x + width : s->view_x + s->view_width;
    for (int row = y; row < y + height; row++) {
        unsigned *to = (unsigned *)((char *)b->pixels + (unsigned long)row * display.pitch);
        int on_view = row >= s->view_y && row < s->view_y + s->view_height && left < right;
        int col = x;
        if (on_view) {
            unsigned long from_row =
                (unsigned long)(row - s->view_y) * s->height / (unsigned long)s->view_height;
            for (; col < left; col++) {
                to[col] = BLACK;
            }
            if (s->indexes != NULL) {  /* each byte through the palette */
                const unsigned char *from = s->indexes + from_row * s->pitch;
                const unsigned *palette = s->palette;
                if (unscaled(s)) {
                    from += left - s->view_x;
                    for (int c = left; c < right; c++) {
                        to[c] = palette[*from++];
                    }
                } else {
                    const unsigned *map = columns + (left - s->view_x);
                    for (int c = left; c < right; c++) {
                        to[c] = palette[from[*map++]];
                    }
                }
            } else {
                const unsigned *from =
                    (const unsigned *)((const char *)s->pixels + from_row * s->pitch);
                if (unscaled(s)) {
                    memcpy(to + left, from + (left - s->view_x), (size_t)(right - left) * 4);
                } else {
                    const unsigned *map = columns + (left - s->view_x);
                    for (int c = left; c < right; c++) {
                        to[c] = from[*map++];
                    }
                }
            }
            col = right;
        }
        for (; col < x + width; col++) {
            to[col] = BLACK;
        }
    }
}

/* The display's rectangle a rectangle of the front screen shows on: the
 * display's columns whose screen column, rounded down, is in it. */
static void view_of(const struct screen *s, int x, int y, int width, int height, int *vx,
                    int *vy, int *vw, int *vh) {
    if (x < 0) {
        width += x;
        x = 0;
    }
    if (y < 0) {
        height += y;
        y = 0;
    }
    if (width > (int)s->width - x) {
        width = (int)s->width - x;
    }
    if (height > (int)s->height - y) {
        height = (int)s->height - y;
    }
    if (width <= 0 || height <= 0) {
        *vw = *vh = 0;
        return;
    }
    unsigned long w = s->width, h = s->height;
    unsigned long left = ((unsigned long)x * s->view_width + w - 1) / w;
    unsigned long right = ((unsigned long)(x + width) * s->view_width + w - 1) / w;
    unsigned long top = ((unsigned long)y * s->view_height + h - 1) / h;
    unsigned long bottom = ((unsigned long)(y + height) * s->view_height + h - 1) / h;
    *vx = s->view_x + (int)left;
    *vy = s->view_y + (int)top;
    *vw = (int)(right - left);
    *vh = (int)(bottom - top);
}

/* A point of the display on the screen: its pixel there, or the nearest
 * one at its edge when the point is on a band. */
static void on_screen(const struct screen *s, int x, int y, int *sx, int *sy) {
    long cx = ((long)x - s->view_x) * (long)s->width / s->view_width;
    long cy = ((long)y - s->view_y) * (long)s->height / s->view_height;
    if (x < s->view_x) {
        cx = 0;
    }
    if (y < s->view_y) {
        cy = 0;
    }
    *sx = cx >= (long)s->width ? (int)s->width - 1 : (int)cx;
    *sy = cy >= (long)s->height ? (int)s->height - 1 : (int)cy;
}

/* Draw the pointer into a buffer, if it is shown, keeping what is under it. */
static void draw_pointer(struct buffer *b) {
    if (!pointer_shown || b->pointer_drawn) {
        return;
    }
    for (int row = 0; row < POINTER_HEIGHT && pointer_y + row < (int)display.height; row++) {
        unsigned *to = (unsigned *)((char *)b->pixels +
                                    (unsigned long)(pointer_y + row) * display.pitch);
        for (int col = 0; col < POINTER_WIDTH && pointer_x + col < (int)display.width; col++) {
            char c = pointer_shape[row][col];
            if (c != ' ') {
                b->under[row][col] = to[pointer_x + col];
                to[pointer_x + col] = c == 'X' ? POINTER_EDGE : POINTER_FILL;
            }
        }
    }
    b->pointer_drawn = 1;
    b->drawn_x = pointer_x;
    b->drawn_y = pointer_y;
}

/* Put back what was under the pointer. */
static void erase_pointer(struct buffer *b) {
    if (!b->pointer_drawn) {
        return;
    }
    b->pointer_drawn = 0;
    for (int row = 0; row < POINTER_HEIGHT && b->drawn_y + row < (int)display.height; row++) {
        unsigned *to = (unsigned *)((char *)b->pixels +
                                    (unsigned long)(b->drawn_y + row) * display.pitch);
        for (int col = 0; col < POINTER_WIDTH && b->drawn_x + col < (int)display.width; col++) {
            if (pointer_shape[row][col] != ' ') {
                to[b->drawn_x + col] = b->under[row][col];
            }
        }
    }
}

/* Whether a buffer has the pointer where it is now, or none if it is hidden. */
static int pointer_right(const struct buffer *b) {
    return pointer_shown ? b->pointer_drawn && b->drawn_x == pointer_x && b->drawn_y == pointer_y
                         : !b->pointer_drawn;
}

static int inside(const struct rect *in, const struct rect *r) {
    return in->x >= r->x && in->y >= r->y && in->x + in->width <= r->x + r->width &&
           in->y + in->height <= r->y + r->height;
}

/* The smallest rectangle around both. */
static struct rect around(const struct rect *a, const struct rect *b) {
    int left = a->x < b->x ? a->x : b->x, top = a->y < b->y ? a->y : b->y;
    int right = a->x + a->width > b->x + b->width ? a->x + a->width : b->x + b->width;
    int bottom = a->y + a->height > b->y + b->height ? a->y + a->height : b->y + b->height;
    return (struct rect){left, top, right - left, bottom - top};
}

static long area(const struct rect *r) {
    return (long)r->width * r->height;
}

/* A buffer lacks one more rectangle: with no room in its list, the one that
 * grows least by it takes it in. */
static void add_stale(struct buffer *b, const struct rect *r) {
    int kept = 0;
    for (int i = 0; i < b->stale_count; i++) {
        if (inside(r, &b->stale[i])) {
            return;
        }
        if (!inside(&b->stale[i], r)) {
            b->stale[kept++] = b->stale[i];
        }
    }
    b->stale_count = kept;
    if (kept < STALE_MAX) {
        b->stale[b->stale_count++] = *r;
        return;
    }
    int best = 0;
    long least = 0;
    for (int i = 0; i < kept; i++) {
        struct rect both = around(&b->stale[i], r);
        long growth = area(&both) - area(&b->stale[i]);
        if (i == 0 || growth < least) {
            best = i;
            least = growth;
        }
    }
    b->stale[best] = around(&b->stale[best], r);
}

/* Copy what a buffer lacks into it, the pointer over it. The pointer already
 * there stays, untouched, when it is right and nothing changes under it. */
static void paint(struct buffer *b) {
    int again = !pointer_right(b);
    for (int i = 0; i < b->stale_count; i++) {
        const struct rect *r = &b->stale[i];
        again |= b->pointer_drawn && r->x < b->drawn_x + POINTER_WIDTH &&
                 b->drawn_x < r->x + r->width && r->y < b->drawn_y + POINTER_HEIGHT &&
                 b->drawn_y < r->y + r->height;
    }
    if (again) {
        erase_pointer(b);
    }
    for (int i = 0; i < b->stale_count; i++) {
        show(b, &b->stale[i]);
    }
    b->stale_count = 0;
    draw_pointer(b);
}

/* Have a signal at every frame, or none any more: whether there is one. */
static int watch_frames(int on) {
    if (on && !watching) {
        sig_set(0, SIG_MASK(frame_bit));  /* none from before */
        watching = display_frames(frame_bit) == 0;
    } else if (!on && watching) {
        display_frames(-1);
        watching = 0;
    }
    return watching;
}

/* Whether the buffer not shown has left the display. If not, the next frame's
 * signal comes, to ask again; with no signal to be had it waits here. */
static int flip_done(void) {
    while (flipping) {
        /* Watched before asked: the frame may begin in between. */
        int signal = watch_frames(1);
        struct display_state state;
        if (display_state(&state) != 0 || !state.pending) {
            flipping = 0;
        } else if (signal) {
            return 0;
        } else {
            msleep(1);
        }
    }
    return 1;
}

/* What the requests waiting changed is copied (or there is nowhere to). */
static void answer_waiting(void) {
    for (int i = 0; i < waiting_count; i++) {
        port_reply(waiting[i]);
    }
    waiting_count = 0;
}

/* Bring the display up to date, as far as it can be now: what changed is
 * copied into the buffer not shown, once it has left the display, and that
 * one is shown. The pointer alone is moved on the buffer shown, as a frame
 * begins (`frame`: one has just begun), before the display gets to it: that
 * reads no pixels of a program that may be drawing. The rest is done at the
 * next frame: its signal is asked for while there is any. */
static void update(int frame) {
    if (!holding || front == NULL) {
        return;
    }
    struct buffer *on = &buffers[showing];
    if (on->stale_count > 0) {
        if (buffer_count == 1) {
            paint(on);
        } else if (!flip_done()) {
            return;
        } else {
            paint(&buffers[showing ^ 1]);
            if (display_flip() >= 0) {
                showing ^= 1;
                flipping = 1;
            } else {
                paint(on);  /* refused: at least it is seen */
            }
        }
        answer_waiting();
    } else if (!pointer_right(on)) {
        if (buffer_count == 2 && !(frame && flip_done()) && watch_frames(1)) {
            return;
        }
        erase_pointer(on);
        draw_pointer(on);
    }
    watch_frames(0);
}

/* A rectangle of the display, clipped to it, shows something else now. */
static void changed(struct rect r) {
    if (r.width <= 0 || r.height <= 0 || !holding) {
        return;
    }
    for (int i = 0; i < buffer_count; i++) {
        add_stale(&buffers[i], &r);
    }
}

/* A rectangle of the front screen has changed. */
static void damaged(int x, int y, int width, int height) {
    struct rect r;
    view_of(front, x, y, width, height, &r.x, &r.y, &r.width, &r.height);
    changed(r);
    update(0);
}

/* The pointer starts hidden, in the middle of the display. */
static void pointer_init(void) {
    pointer_x = (int)display.width / 2;
    pointer_y = (int)display.height / 2;
    pointer_shown = 0;
    pointer_buttons = 0;
}

/* Show all of the front screen, its bands and the pointer. */
static void show_front(void) {
    changed((struct rect){0, 0, (int)display.width, (int)display.height});
    update(0);
}

static struct screen *key_screen(void) {
    if (!holding || front == NULL) {
        return NULL;
    }
    return front->keys_to != NULL ? front->keys_to : front;
}

static void focus_changed(struct screen *previous) {
    if (previous == NULL || !previous->watch_focus || previous == key_screen()) {
        return;
    }
    /* A client must see the reset even if its queue is full. Put it after
     * the older events so they cannot make a released key stick again. */
    if (previous->head - previous->tail == SCREEN_PENDING) {
        previous->tail++;
        previous->lost++;
    }
    previous->pending[previous->head++ % SCREEN_PENDING] =
        (struct input_event){.type = SCREEN_EVENT_FOCUS_LOST};
    previous->last_moved = 0;
}

static void to_front(struct screen *screen) {
    struct screen *previous = key_screen();
    front = screen;
    focus_changed(previous);
    if (holding) {
        show_front();
        input_focus(screen->owner);
    }
    printf("screens: screen %d in front (%s)\n", screen->id, screen->title);
}

/* The display is ours: its buffers, holding nothing of the front screen yet.
 * The console's buffer may still be about to be shown. */
static void take_buffers(void) {
    struct display_state state;
    memset(buffers, 0, sizeof(buffers));
    buffers[0].pixels = (unsigned *)display.addr;
    buffer_count = 1;
    showing = flipping = 0;
    if (display_state(&state) == 0 && state.buffers[1] != 0) {
        buffers[0].pixels = (unsigned *)state.buffers[0];
        buffers[1].pixels = (unsigned *)state.buffers[1];
        buffer_count = 2;
        showing = (int)(state.shown & 1);
        flipping = state.pending != 0;
    }
}

/* Take the display and the keyboard from the console (the first screen
 * opens), or give them back (the last one closed: the console redraws). */
static int hold(int on) {
    struct screen *previous = key_screen();
    if (on) {
        if (fb_claim(1) != 0) {
            return -1;
        }
        if (input_claim(input_bit) != 0) {
            fb_claim(0);
            return -1;
        }
        take_buffers();
    } else {
        input_claim(-1);
        fb_claim(0);
        meta_m_held = 0;
        watch_frames(0);
        answer_waiting();  /* nothing is copied now: the console draws */
    }
    holding = on;
    focus_changed(previous);
    return 0;
}

/* --- Screens ------------------------------------------------------------------- */

static int index_of(const struct screen *screen) {
    for (int i = 0; i < screen_count; i++) {
        if (screens[i] == screen) {
            return i;
        }
    }
    return -1;
}

/* Stop watching a program that has no screen left and borrows nothing. */
static void unwatch(int owner) {
    if (owner == lent_to) {
        return;
    }
    for (int i = 0; i < screen_count; i++) {
        if (screens[i]->owner == owner) {
            return;
        }
    }
    sig_on_end(owner, -1);
}

/* Whether a request's pixels make a screen: 32-bit pixels or indexes (not
 * both), a size in range, and rows as long as its width. */
static int pixels_ok(const struct screen_request *request) {
    int indexed = request->indexes != NULL;
    return (request->pixels != NULL) != indexed && request->width >= SCREEN_MIN_SIZE &&
           request->width <= SCREEN_MAX_WIDTH && request->height >= SCREEN_MIN_SIZE &&
           request->height <= SCREEN_MAX_HEIGHT &&
           (indexed ? request->pitch >= (unsigned)request->width
                    : request->pitch >= (unsigned)request->width * 4 && request->pitch % 4 == 0);
}

static struct screen *open_screen(int owner, const struct screen_request *request) {
    /* Watch its program, which may have ended since it asked. */
    if (screen_count == MAX_SCREENS || lent_to != 0 || !pixels_ok(request) ||
        (request->indexes != NULL && request->palette == NULL) || request->port <= 0 || sig_on_end(owner, end_bit) != 0) {
        return NULL;
    }
    if (!holding && hold(1) != 0) {
        printf("screens: the display or the keyboard is taken\n");
        unwatch(owner);
        return NULL;
    }
    struct screen *screen = calloc(1, sizeof(*screen));
    if (screen == NULL) {
        unwatch(owner);
        if (screen_count == 0 && holding) {
            hold(0);
        }
        return NULL;
    }
    screen->id = next_id++;
    screen->owner = owner;
    screen->port = request->port;
    screen->width = (unsigned)request->width;
    screen->height = (unsigned)request->height;
    screen->pitch = request->pitch;
    screen->pixels = request->pixels;
    screen->indexes = request->indexes;
    screen->palette = request->indexes != NULL ? request->palette : NULL;
    screen->pixel_width = screen->pixel_height = 1;
    fit(screen);
    snprintf(screen->title, sizeof(screen->title), "%s", request->title != NULL ? request->title : "");
    screens[screen_count++] = screen;
    printf("screens: screen %d open for %s (pid %d), %ux%u%s\n", screen->id, screen->title,
           owner, screen->width, screen->height, screen->indexes != NULL ? ", indexed" : "");
    to_front(screen);
    return screen;
}

/* The screen shows at a new scale: its size or its pixels' shape changed. */
static void rescale(struct screen *screen) {
    fit(screen);
    if (columns_for == screen) {
        columns_for = NULL;
    }
    printf("screens: screen %d (%s) is %ux%u, shown %dx%d\n", screen->id, screen->title,
           screen->width, screen->height, screen->view_width, screen->view_height);
    if (screen == front && holding) {
        show_front();
    }
}

/* The screen's new pixels and size, from its program. The old ones are no
 * longer read once this returns. */
static int resize_screen(struct screen *screen, const struct screen_request *request) {
    /* Of the same kind: an indexed screen stays one, with its palette. */
    if (!pixels_ok(request) || (request->indexes != NULL) != (screen->indexes != NULL)) {
        return -1;
    }
    screen->width = (unsigned)request->width;
    screen->height = (unsigned)request->height;
    screen->pitch = request->pitch;
    screen->pixels = request->pixels;
    screen->indexes = request->indexes;
    rescale(screen);
    return 0;
}

/* The shape of the screen's pixels, from its program. */
static int shape_screen(struct screen *screen, const struct screen_request *request) {
    if (request->width < 1 || request->width > SCREEN_MAX_SHAPE || request->height < 1 ||
        request->height > SCREEN_MAX_SHAPE) {
        return -1;
    }
    screen->pixel_width = (unsigned)request->width;
    screen->pixel_height = (unsigned)request->height;
    rescale(screen);
    return 0;
}

static void close_screen(struct screen *screen, const char *why) {
    int i = index_of(screen);
    if (i < 0) {
        return;
    }
    struct screen *keys_to = screen->keys_to;
    for (int j = i; j < screen_count - 1; j++) {
        screens[j] = screens[j + 1];
    }
    screen_count--;
    printf("screens: screen %d closed (%s), %s\n", screen->id, screen->title, why);
    if (screen_count == 0) {
        front = NULL;
        if (holding) {
            hold(0);
        }
    } else if (screen == front) {
        /* The screen its keys went to, else the next one opened after it,
         * or the first. */
        to_front(keys_to != NULL ? keys_to : screens[i < screen_count ? i : 0]);
    }
    for (int j = 0; j < screen_count; j++) {
        if (screens[j]->keys_to == screen) {
            screens[j]->keys_to = NULL;  /* their keys are their own again */
            screens[j]->keys_front = 0;
        }
    }
    unwatch(screen->owner);
    if (columns_for == screen) {
        columns_for = NULL;
    }
    if (screen->out != NULL) {
        screen->out->screen = NULL;  /* it comes back later, to an empty pool slot */
    }
    free(screen);
}

/* --- Lending ------------------------------------------------------------------ */

/* Take the display and the keyboard back once nothing is lent and a screen
 * is open, and show the front screen. A borrower that returned them still
 * claimed keeps them: then this is tried again at the manager's next wake. */
static void reclaim(void) {
    if (holding || lent_to != 0 || screen_count == 0) {
        return;
    }
    if (hold(1) != 0) {
        if (!reclaim_failed) {
            printf("screens: the display or the keyboard is still taken\n");
        }
        reclaim_failed = 1;
        return;
    }
    reclaim_failed = 0;
    to_front(front);
}

static int lend(int borrower) {
    if (lent_to != 0 || sig_on_end(borrower, end_bit) != 0) {
        return -1;
    }
    if (holding) {
        hold(0);  /* the console redraws */
    }
    lent_to = borrower;
    printf("screens: the display and the keyboard lent to pid %d\n", borrower);
    return 0;
}

static void lend_ends(const char *why) {
    int borrower = lent_to;
    lent_to = 0;
    unwatch(borrower);
    printf("screens: the display and the keyboard back, %s\n", why);
    reclaim();
}

/* The screens of programs that have ended, and a borrower that ended:
 * sig_on_end refuses a process that is gone (and watches again one that is
 * not). */
static void close_ended(void) {
    if (lent_to != 0 && sig_on_end(lent_to, end_bit) != 0) {
        lend_ends("their borrower ended");
    }
    for (int i = 0; i < screen_count;) {
        struct screen *screen = screens[i];
        if (sig_on_end(screen->owner, end_bit) != 0) {
            close_screen(screen, "its program ended");
        } else {
            i++;
        }
    }
}

/* --- Requests ------------------------------------------------------------------ */

/* Keep a request until what it changed is copied. With no room for it, its
 * program goes on at once: its picture may be seen half drawn for a frame. */
static void reply_later(void *message) {
    if (waiting_count == MAX_WAITING) {
        port_reply(message);
    } else {
        waiting[waiting_count++] = message;
    }
}

/* Whether the front screen's pixels are still to be copied. */
static int to_copy(void) {
    return holding && front != NULL && buffers[showing].stale_count > 0;
}

/* Carry out one program's request; `sender` is its pid. Returns whether its
 * reply is to wait until the front screen is copied (reply_later). */
static int serve(struct screen_request *request, int sender) {
    request->result = -1;
    if (request->op == SCREEN_OPEN) {
        struct screen *screen = open_screen(sender, request);
        request->screen = screen;
        request->id = screen != NULL ? screen->id : 0;
        request->pid = getpid();
        request->result = screen != NULL ? 0 : -1;
        return screen != NULL && to_copy();  /* then it draws */
    }
    if (request->op == SCREEN_LEND) {
        request->result = lend(sender);
        return 0;
    }
    if (request->op == SCREEN_RETURN) {
        if (sender == lent_to) {
            lend_ends("returned");
            request->result = 0;
        }
        return 0;
    }
    struct screen *screen = request->screen;
    if (index_of(screen) < 0 || screen->owner != sender) {
        return 0;  /* not a screen of its own */
    }
    switch (request->op) {
    case SCREEN_DAMAGE:
        if (screen == front) {
            damaged(request->x, request->y, request->width, request->height);
        }
        request->result = 0;
        return screen == front && to_copy();
    case SCREEN_FRONT:
        if (screen != front) {
            to_front(screen);
        }
        request->result = 0;
        return to_copy();
    case SCREEN_RESIZE:
        request->result = resize_screen(screen, request);
        return request->result == 0 && screen == front && to_copy();
    case SCREEN_SHAPE:
        request->result = shape_screen(screen, request);
        return request->result == 0 && screen == front && to_copy();
    case SCREEN_PALETTE:
        if (screen->indexes == NULL) {
            break;
        }
        if (screen == front) {  /* else it is copied with it when it comes to front */
            damaged(0, 0, (int)screen->width, (int)screen->height);
        }
        request->result = 0;
        return screen == front && to_copy();
    case SCREEN_KEYS: {
        struct screen *to = NULL;
        for (int i = 0; i < screen_count && request->id != 0; i++) {
            to = screens[i]->id == request->id ? screens[i] : to;
        }
        if (request->id == 0 || (to != NULL && to != screen)) {
            struct screen *previous = key_screen();
            screen->keys_to = to;
            screen->keys_front = to != NULL && (request->flags & SCREEN_KEYS_FRONT) != 0;
            focus_changed(previous);
            request->result = 0;
        }
        break;
    }
    case SCREEN_WATCH_FOCUS:
        screen->watch_focus = 1;
        request->result = 0;
        break;
    case SCREEN_CLOSE:
        close_screen(screen, "closed by its program");
        request->result = 0;
        break;
    default:
        break;
    }
    return 0;
}

/* --- Keys ---------------------------------------------------------------------- */

static int is_meta_m(const struct input_event *event) {
    return event->keycode == KEY_M && (event->modifiers & INPUT_MOD_GUI) != 0;
}

/* Meta+M brings the next screen to front; every other key goes to the front
 * screen's program. Returns whether the event was the manager's own. */
static int hotkey(const struct input_event *event) {
    if (event->type == INPUT_EVENT_KEY_DOWN && is_meta_m(event)) {
        meta_m_held = 1;
        if (screen_count > 1) {
            int i = index_of(front);
            to_front(screens[(i + 1) % screen_count]);
        }
        return 1;
    }
    if (event->type == INPUT_EVENT_KEY_UP && event->keycode == KEY_M && meta_m_held) {
        meta_m_held = 0;
        return 1;
    }
    return 0;
}

/* Send the screen's program its waiting events, a message at a time: the
 * next once it has replied to the last. */
static void send_events(struct screen *screen) {
    if (screen->out != NULL || screen->head == screen->tail) {
        return;
    }
    struct batch *b = NULL;
    for (int i = 0; i < MAX_BATCHES && b == NULL; i++) {
        b = batches[i].busy ? NULL : &batches[i];
    }
    if (b == NULL) {
        return;  /* all out: when one comes back */
    }
    int n = 0;
    while (n < SCREEN_BATCH && screen->tail != screen->head) {
        b->events.events[n++] = screen->pending[screen->tail++ % SCREEN_PENDING];
    }
    b->events.count = n;
    b->screen = screen;
    b->busy = 1;
    if (port_put(screen->port, &b->events, reply_port) != 0) {
        b->busy = 0;  /* its program has ended: the screen closes at its end signal */
        return;
    }
    screen->out = b;
}

/* A message of events back from a program, replied or returned. */
static void batch_back(void *msg) {
    for (int i = 0; i < MAX_BATCHES; i++) {
        struct batch *b = &batches[i];
        if (b->busy && &b->events == msg) {
            struct screen *screen = b->screen;
            b->busy = 0;
            b->screen = NULL;
            if (screen != NULL) {
                screen->out = NULL;
                send_events(screen);
            }
            return;
        }
    }
}

/* Fill any free batches the screens waited for. */
static void send_all(void) {
    for (int i = 0; i < screen_count; i++) {
        send_events(screens[i]);
    }
}

/* Queue an event for the screen's program. A move alone (`moved`: no button
 * changed, no wheel) that follows one not sent yet takes its place: a busy
 * program gets where the pointer is now, not every step it took, and a
 * click stays where it was. */
static void deliver(struct screen *screen, const struct input_event *event, int moved) {
    if (moved && screen->last_moved && screen->head != screen->tail) {
        screen->pending[(screen->head - 1) % SCREEN_PENDING] = *event;
        return;
    }
    if (screen->head - screen->tail == SCREEN_PENDING) {
        screen->lost++;
        return;
    }
    screen->pending[screen->head++ % SCREEN_PENDING] = *event;
    screen->last_moved = moved;
}

static int clamp(long value, int max) {
    return value < 0 ? 0 : value > max ? max : (int)value;
}

/* Move the pointer (shown, if it was hidden), and give the front screen's
 * program the event with the pointer's position on its screen. */
static void mouse(const struct input_event *event) {
    int x, y;
    if (event->flags & INPUT_FLAG_ABSOLUTE) {
        x = clamp((long)event->x * (long)display.width / (INPUT_ABS_MAX + 1), (int)display.width - 1);
        y = clamp((long)event->y * (long)display.height / (INPUT_ABS_MAX + 1),
                  (int)display.height - 1);
    } else {
        x = clamp((long)pointer_x + event->x, (int)display.width - 1);
        y = clamp((long)pointer_y + event->y, (int)display.height - 1);
    }
    int moved = x != pointer_x || y != pointer_y;
    int clicked = event->buttons != pointer_buttons;
    if (!moved && !clicked && event->wheel == 0) {
        return;  /* against the edge: nothing happened */
    }
    if (moved || (clicked && !pointer_shown)) {
        pointer_x = x;
        pointer_y = y;
        pointer_shown = 1;
        update(0);
    }
    pointer_buttons = event->buttons;
    if (front != NULL) {
        struct input_event there = *event;
        int sx, sy;
        on_screen(front, x, y, &sx, &sy);
        there.flags &= (unsigned char)~INPUT_FLAG_ABSOLUTE;
        there.x = (short)sx;
        there.y = (short)sy;
        deliver(front, &there, moved && !clicked && event->wheel == 0);
    }
}

/* Typing hides the pointer; a modifier alone does not (Shift+click). */
static void typed(const struct input_event *event) {
    if (event->type == INPUT_EVENT_KEY_DOWN && (event->keycode < KEY_LEFT_CTRL ||
                                               event->keycode > KEY_RIGHT_GUI)) {
        pointer_shown = 0;
        update(0);
    }
}

/* A key goes to the front screen's program, or to the program of the
 * screen it sends its keys to (SCREEN_KEYS), which a key pressed brings to
 * front first when asked: not a key's release, nor a modifier alone. */
static void route(const struct input_event *event) {
    if (event->type == INPUT_EVENT_MOUSE) {
        mouse(event);
        return;
    }
    typed(event);
    if (hotkey(event) || front == NULL) {
        return;
    }
    struct screen *to = front->keys_to != NULL ? front->keys_to : front;
    if (to != front && front->keys_front && event->type == INPUT_EVENT_KEY_DOWN &&
        (event->keycode < KEY_LEFT_CTRL || event->keycode > KEY_RIGHT_GUI)) {
        to_front(to);
    }
    deliver(to, event, 0);
}

/* --- The programs -------------------------------------------------------------- */

/* Start each "program [args]" of argv, separated by "+". */
static void start_programs(int argc, char **argv, int child_bit) {
    int start = 0;
    for (int i = 0; i <= argc; i++) {
        if (i < argc && strcmp(argv[i], "+") != 0) {
            continue;
        }
        if (i > start && program_count < MAX_PROGRAMS) {
            int pid = spawn_flags(argv[start], i - start, argv + start,
                                  SPAWN_NOWAIT | SPAWN_SIGNAL(child_bit));
            if (pid < 0) {
                printf("screens: cannot run %s\n", argv[start]);
            } else {
                programs[program_count++] = pid;
            }
        }
        start = i + 1;
    }
}

static void reap_programs(void) {
    for (int i = 0; i < program_count;) {
        int code;
        if (waitpid(programs[i], &code, WNOHANG) == programs[i]) {
            programs[i] = programs[--program_count];
        } else {
            i++;
        }
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fputs("usage: screens program [args] [+ program [args]]...\n", stderr);
        return 2;
    }
    if (fb_info(&display) != 0 || display.bpp != 32) {
        fputs("screens: no 32-bit display\n", stderr);
        return 1;
    }
    if (port_find(SCREENS_PORT) >= 0) {
        fputs("screens: a screen manager runs already\n", stderr);
        return 1;
    }
    int port = port_create(SCREENS_PORT);
    reply_port = port_create(NULL);
    int port_bit = sig_alloc(-1), child_bit = sig_alloc(-1);
    input_bit = sig_alloc(-1);
    end_bit = sig_alloc(-1);
    frame_bit = sig_alloc(-1);
    if (port < 0 || reply_port < 0 || port_bit < 0 || input_bit < 0 || child_bit < 0 ||
        end_bit < 0 || frame_bit < 0 || port_signal(port, port_bit) != 0 || port_signal(reply_port, port_bit) != 0) {
        fputs("screens: no port\n", stderr);
        return 1;
    }
    pointer_init();
    printf("screens: %ux%u, Meta+M brings the next screen to front\n", display.width,
           display.height);
    fflush(stdout);
    start_programs(argc - 1, argv + 1, child_bit);

    unsigned all = SIG_MASK(port_bit) | SIG_MASK(input_bit) | SIG_MASK(child_bit) |
                   SIG_MASK(end_bit) | SIG_MASK(frame_bit);
    while (screen_count > 0 || program_count > 0 || lent_to != 0) {
        unsigned got = sig_wait(all);
        if (got & SIG_MASK(frame_bit)) {
            update(1);  /* first: the display has just begun a frame */
        }
        struct port_message message;
        while (port_get(reply_port, &message) == 1) {
            batch_back(message.msg);  /* replied, or returned by a program that ended */
        }
        while (port_get(port, &message) == 1) {
            if (message.kind == PORT_MESSAGE) {
                if (serve(message.msg, message.sender)) {
                    reply_later(message.msg);
                } else {
                    port_reply(message.msg);
                }
            }
        }
        struct input_event events[INPUT_READ_MAX];
        int count;
        while ((count = input_read(events, INPUT_READ_MAX)) > 0) {
            for (int i = 0; i < count; i++) {
                route(&events[i]);
            }
        }
        if (got & SIG_MASK(end_bit)) {
            close_ended();
        }
        if (got & SIG_MASK(child_bit)) {
            reap_programs();
        }
        send_all();
        reclaim();
        fflush(stdout);
    }
    printf("screens: done\n");
    port_delete(port);
    port_delete(reply_port);
    return 0;
}
