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
 * screen to front.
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
static int lent_to;          /* the pid the display and the keyboard are lent to */
static int reclaim_failed;   /* taking them back failed, and was reported */

static int programs[MAX_PROGRAMS];  /* the children still running */
static int program_count;

/* The pointer: its hot spot on the display, whether it is shown, and where
 * it is drawn (when it is). The pixels under it are the front screen's, so
 * hiding it is copying them again. */
static int pointer_x, pointer_y;
static int pointer_shown;
static int pointer_drawn, drawn_x, drawn_y;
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

/* --- The display --------------------------------------------------------------- */

/* Where a screen shows on the display: scaled by the largest whole factor
 * when that is 2 or more, otherwise to fill the display's width or height
 * (larger or smaller), its aspect kept; centred. */
static void fit(struct screen *screen) {
    unsigned long w = screen->width, h = screen->height;
    unsigned long dw = display.width, dh = display.height;
    unsigned long k = dw / w < dh / h ? dw / w : dh / h;
    if (k >= 2) {
        w *= k;
        h *= k;
    } else if (w * dh <= h * dw) {  /* as tall as the display */
        w = (w * dh + h / 2) / h;
        h = dh;
    } else {                        /* as wide */
        h = (h * dw + w / 2) / w;
        w = dw;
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

/* Show a rectangle of the display, clipped to it: the front screen where
 * its view is, scaled, black on the bands. Over the pointer too. */
static void show(int x, int y, int width, int height) {
    if (front == NULL || !holding) {
        return;
    }
    if (x < 0) {
        width += x;
        x = 0;
    }
    if (y < 0) {
        height += y;
        y = 0;
    }
    if (width > (int)display.width - x) {
        width = (int)display.width - x;
    }
    if (height > (int)display.height - y) {
        height = (int)display.height - y;
    }
    if (width <= 0 || height <= 0) {
        return;
    }
    const struct screen *s = front;
    if (columns_for != s) {
        map_columns(s);
    }
    int left = x > s->view_x ? x : s->view_x;  /* the part of each row on the view */
    int right = x + width < s->view_x + s->view_width ? x + width : s->view_x + s->view_width;
    for (int row = y; row < y + height; row++) {
        unsigned *to = (unsigned *)((char *)display.addr + (unsigned long)row * display.pitch);
        int on_view = row >= s->view_y && row < s->view_y + s->view_height && left < right;
        int col = x;
        if (on_view) {
            unsigned long from_row =
                (unsigned long)(row - s->view_y) * s->height / (unsigned long)s->view_height;
            const unsigned *from =
                (const unsigned *)((const char *)s->pixels + from_row * s->pitch);
            for (; col < left; col++) {
                to[col] = BLACK;
            }
            if (unscaled(s)) {
                memcpy(to + left, from + (left - s->view_x), (size_t)(right - left) * 4);
            } else {
                const unsigned *map = columns + (left - s->view_x);
                for (int c = left; c < right; c++) {
                    to[c] = from[*map++];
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

static void clear_display(void) {
    for (unsigned row = 0; row < display.height; row++) {
        unsigned *to = (unsigned *)((char *)display.addr + (unsigned long)row * display.pitch);
        for (unsigned x = 0; x < display.width; x++) {
            to[x] = BLACK;
        }
    }
    pointer_drawn = 0;
}

/* Draw the pointer over the front screen, if it is shown. */
static void draw_pointer(void) {
    if (!pointer_shown || front == NULL || !holding) {
        return;
    }
    for (int row = 0; row < POINTER_HEIGHT && pointer_y + row < (int)display.height; row++) {
        unsigned *to = (unsigned *)((char *)display.addr +
                                    (unsigned long)(pointer_y + row) * display.pitch);
        for (int col = 0; col < POINTER_WIDTH && pointer_x + col < (int)display.width; col++) {
            char c = pointer_shape[row][col];
            if (c != ' ') {
                to[pointer_x + col] = c == 'X' ? POINTER_EDGE : POINTER_FILL;
            }
        }
    }
    pointer_drawn = 1;
    drawn_x = pointer_x;
    drawn_y = pointer_y;
}

/* Show the front screen where the pointer was drawn. */
static void erase_pointer(void) {
    if (pointer_drawn) {
        pointer_drawn = 0;
        show(drawn_x, drawn_y, POINTER_WIDTH, POINTER_HEIGHT);
    }
}

/* Copy a rectangle of the front screen to the display, scaled, the
 * pointer kept over it. */
static void copy_rect(int x, int y, int width, int height) {
    int vx, vy, vw, vh;
    view_of(front, x, y, width, height, &vx, &vy, &vw, &vh);
    if (vw <= 0 || vh <= 0) {
        return;
    }
    show(vx, vy, vw, vh);
    if (pointer_drawn && vx < drawn_x + POINTER_WIDTH && drawn_x < vx + vw &&
        vy < drawn_y + POINTER_HEIGHT && drawn_y < vy + vh) {
        draw_pointer();
    }
}

/* The pointer starts hidden, in the middle of the display. */
static void pointer_init(void) {
    pointer_x = (int)display.width / 2;
    pointer_y = (int)display.height / 2;
    pointer_shown = pointer_drawn = 0;
    pointer_buttons = 0;
}

/* Show all of the front screen, its bands and the pointer. */
static void show_front(void) {
    show(0, 0, (int)display.width, (int)display.height);
    draw_pointer();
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
        clear_display();
    } else {
        input_claim(-1);
        fb_claim(0);
        meta_m_held = 0;
        pointer_drawn = 0;  /* the console draws over it */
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

/* Whether a request's pixels make a screen: a size in range, and rows
 * as long as its width. */
static int pixels_ok(const struct screen_request *request) {
    return request->pixels != NULL && request->width >= SCREEN_MIN_SIZE &&
           request->width <= SCREEN_MAX_WIDTH && request->height >= SCREEN_MIN_SIZE &&
           request->height <= SCREEN_MAX_HEIGHT &&
           request->pitch >= (unsigned)request->width * 4 && request->pitch % 4 == 0;
}

static struct screen *open_screen(int owner, const struct screen_request *request) {
    /* Watch its program, which may have ended since it asked. */
    if (screen_count == MAX_SCREENS || lent_to != 0 || !pixels_ok(request) ||
        request->port <= 0 || sig_on_end(owner, end_bit) != 0) {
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
    fit(screen);
    snprintf(screen->title, sizeof(screen->title), "%s", request->title != NULL ? request->title : "");
    screens[screen_count++] = screen;
    printf("screens: screen %d open for %s (pid %d), %ux%u\n", screen->id, screen->title, owner,
           screen->width, screen->height);
    to_front(screen);
    return screen;
}

/* The screen's new pixels and size, from its program. The old ones are no
 * longer read once this returns. */
static int resize_screen(struct screen *screen, const struct screen_request *request) {
    if (!pixels_ok(request)) {
        return -1;
    }
    screen->width = (unsigned)request->width;
    screen->height = (unsigned)request->height;
    screen->pitch = request->pitch;
    screen->pixels = request->pixels;
    fit(screen);
    if (columns_for == screen) {
        columns_for = NULL;
    }
    printf("screens: screen %d (%s) is %ux%u\n", screen->id, screen->title, screen->width,
           screen->height);
    if (screen == front && holding) {
        show_front();
    }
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

/* Carry out one program's request; `sender` is its pid. */
static void serve(struct screen_request *request, int sender) {
    request->result = -1;
    if (request->op == SCREEN_OPEN) {
        struct screen *screen = open_screen(sender, request);
        request->screen = screen;
        request->id = screen != NULL ? screen->id : 0;
        request->pid = getpid();
        request->result = screen != NULL ? 0 : -1;
        return;
    }
    if (request->op == SCREEN_LEND) {
        request->result = lend(sender);
        return;
    }
    if (request->op == SCREEN_RETURN) {
        if (sender == lent_to) {
            lend_ends("returned");
            request->result = 0;
        }
        return;
    }
    struct screen *screen = request->screen;
    if (index_of(screen) < 0 || screen->owner != sender) {
        return;  /* not a screen of its own */
    }
    switch (request->op) {
    case SCREEN_DAMAGE:
        if (screen == front) {
            copy_rect(request->x, request->y, request->width, request->height);
        }
        request->result = 0;
        break;
    case SCREEN_FRONT:
        if (screen != front) {
            to_front(screen);
        }
        request->result = 0;
        break;
    case SCREEN_RESIZE:
        request->result = resize_screen(screen, request);
        break;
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
        erase_pointer();
        pointer_x = x;
        pointer_y = y;
        pointer_shown = 1;
        draw_pointer();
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
        erase_pointer();
        pointer_shown = 0;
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
    if (port < 0 || reply_port < 0 || port_bit < 0 || input_bit < 0 || child_bit < 0 ||
        end_bit < 0 || port_signal(port, port_bit) != 0 || port_signal(reply_port, port_bit) != 0) {
        fputs("screens: no port\n", stderr);
        return 1;
    }
    pointer_init();
    printf("screens: %ux%u, Meta+M brings the next screen to front\n", display.width,
           display.height);
    fflush(stdout);
    start_programs(argc - 1, argv + 1, child_bit);

    unsigned all = SIG_MASK(port_bit) | SIG_MASK(input_bit) | SIG_MASK(child_bit) |
                   SIG_MASK(end_bit);
    while (screen_count > 0 || program_count > 0 || lent_to != 0) {
        unsigned got = sig_wait(all);
        struct port_message message;
        while (port_get(reply_port, &message) == 1) {
            batch_back(message.msg);  /* replied, or returned by a program that ended */
        }
        while (port_get(port, &message) == 1) {
            if (message.kind == PORT_MESSAGE) {
                serve(message.msg, message.sender);
                port_reply(message.msg);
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
