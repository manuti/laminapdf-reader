// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

/* The shared document canvas: layout, gestures and their physics, tile scheduling and compositing.
 *
 * Threads. lpr_canvas_touch and lpr_canvas_request_* are called on the UI thread. lpr_canvas_gpu_*,
 * lpr_canvas_resize and lpr_canvas_draw are called on the thread that owns the graphics context (the
 * compositor thread). The wake callback may be called on any thread: it asks the shell for a frame.
 * Nothing runs at rest: the canvas asks for frames only while something moves or a tile is ready.
 *
 * E-paper. With lpr_canvas_display.epaper set, a frame is presented only when it shows final content
 * (every visible tile at full quality), except for a light preview while fingers move; each presented
 * frame says which kind of screen update it needs, and the shell asks the panel for it. */
#ifndef LAMINAPDF_READER_CANVAS_H
#define LAMINAPDF_READER_CANVAS_H

#include <stdint.h>

#include <laminapdf_reader/reader.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lpr_canvas lpr_canvas;

/* Events for the shell, called on the UI thread from within lpr_canvas_touch and the commands. */
typedef enum lpr_canvas_event {
    LPR_EVENT_MENU = 1,      /* a tap on the centre of a paged (or e-paper) screen: show or hide the menu    */
    LPR_EVENT_PAGE = 2,      /* the page read changed; value is the new page, 0-based                        */
    LPR_EVENT_LINK = 3,      /* a tap on a link to a web address or e-mail: take it with lpr_canvas_take_link  */
    LPR_EVENT_SELECTION = 4, /* the text selection changed, appeared or went: lpr_canvas_selection       */
    LPR_EVENT_COMMENT = 5,   /* a tap on a comment on a page: read it as LPR_COMMENT_TAPPED (it is marked) */
    LPR_EVENT_EDIT = 6       /* ink was added or removed, undone or redone, or saved: lpr_canvas_edit_state;
                                value is an LPR_EDIT_ERROR_* when an edit could not be made, else 0      */
} lpr_canvas_event;

typedef struct lpr_canvas_options {
    uint32_t size;
    int threads;              /* render workers, below normal priority; 0 = cores - 2 (at least 1)        */
    int tile_size;            /* tile edge in pixels; 0 = 512                                             */
    int64_t cache_bytes;      /* GPU memory for tiles; 0 = 192 MiB                                        */
    float density;            /* device pixels per density-independent pixel (1 dp = 1/160 in); 0 = 1     */
    void (*wake)(void* user); /* asks the shell for a frame; any thread                               */
    void* wake_user;
    void (*event)(void* user, lpr_canvas_event event, int value); /* UI thread; may be null           */
    void* event_user;
    float fling_time_constant; /* seconds for a fling's speed to fall to 1/e (platform feel); 0 = 0.35  */
} lpr_canvas_options;

void lpr_canvas_options_init(lpr_canvas_options* options);
lpr_status lpr_canvas_create(lpr_core* core, const lpr_canvas_options* options, lpr_canvas** out);
/* Call after lpr_canvas_gpu_detach. */
void lpr_canvas_destroy(lpr_canvas* canvas);

/* Opens a document in the canvas, replacing the previous one. The descriptor stays the caller's. */
lpr_status lpr_canvas_open_fd(lpr_canvas* canvas, int fd, const char* password);
lpr_status lpr_canvas_open_file(lpr_canvas* canvas, const char* path, const char* password);
int lpr_canvas_page_count(const lpr_canvas* canvas);

/* ---- reading and display (UI thread) -------------------------------------------------------------- */

/* Paged: one page fills the screen; taps on the left and right thirds and swipes turn pages, the centre
   sends LPR_EVENT_MENU, and a zoomed page is read in steps of one screen. Otherwise one continuous strip. */
void lpr_canvas_set_paged(lpr_canvas* canvas, int paged);

/* How pages are laid out. Changing it keeps the page being read. */
typedef struct lpr_canvas_layout {
    uint32_t size;
    int horizontal;    /* continuous reading across instead of down (fit then means the screen height)   */
    int spreads;       /* two pages side by side                                                          */
    int cover_alone;   /* with spreads: the first page alone, as a book's cover (default on)              */
    int right_to_left; /* the earlier page of a pair on the right, spreads across from the right; side
                          taps and swipes go forward to the left                                         */
} lpr_canvas_layout;

void lpr_canvas_layout_init(lpr_canvas_layout* layout);
void lpr_canvas_set_layout(lpr_canvas* canvas, const lpr_canvas_layout* layout);
/* Paged: whether taps on the side zones turn pages (on by default; off when pages turn with keys only). */
void lpr_canvas_set_tap_turns(lpr_canvas* canvas, int on);
/* Next (+1) or previous (-1) screen in reading order (page keys, volume keys). */
void lpr_canvas_turn(lpr_canvas* canvas, int delta);
void lpr_canvas_go_to_page(lpr_canvas* canvas, int page);
/* The page read, 0-based: the page on screen when paged, else the first page at the top of the screen. */
int lpr_canvas_current_page(lpr_canvas* canvas);
/* Zoom by a factor around the centre of the screen (keyboard and menu zoom). */
void lpr_canvas_zoom_by(lpr_canvas* canvas, float factor);
/* Zoom by a factor around a point of the view, in pixels (pointer zoom: a trackpad pinch, Ctrl or Command with the
   wheel). */
void lpr_canvas_zoom_at(lpr_canvas* canvas, float factor, float x_px, float y_px);
/* Moves the view by dx, dy pixels, positive towards the right and the bottom of the document (wheels, trackpads,
   arrow keys). Stops a fling. Paged, the view stays within the pages shown: turn with lpr_canvas_turn. */
void lpr_canvas_scroll(lpr_canvas* canvas, float dx_px, float dy_px);
/* Zoom to the whole page (paged) or to the width of the pages (continuous). */
void lpr_canvas_fit(lpr_canvas* canvas);
/* Shows a point of a page, y from its top in 0..1 of its height: at the top of the screen when continuous;
   paged, the whole page. */
void lpr_canvas_go_to(lpr_canvas* canvas, int page, float y);
/* Where reading is, to come back to it with lpr_canvas_go_to: returns the page and puts in *y (which may be NULL)
   the point of it at the top of the screen; 0 when paged or reading across. */
int lpr_canvas_reading_point(lpr_canvas* canvas, float* y);
/* The identity of the open document's bytes, 64 hexadecimal digits and a NUL, as in lpr_document_summary: the key
   for remembered positions. Returns 0, with an empty string, when no document is open. */
int lpr_canvas_fingerprint(lpr_canvas* canvas, char out[65]);

/* ---- the document's own wishes and its file ------------------------------------------------------------ */

/* How the file asks to be shown: the app may use these as the document's defaults; the reader's choice wins. */
typedef struct lpr_document_prefs {
    uint32_t size;
    int right_to_left; /* pages are read right to left                                                      */
    int spreads;       /* -1 the file says nothing, 0 one page, 1 two pages side by side, 2 two pages with the
                          first alone (odd pages on the right)                                               */
    int show_title;    /* show the title rather than the file name                                          */
    char title[256];   /* the document's title (UTF-8, cut at a character); "" when it has none             */
} lpr_document_prefs;

void lpr_document_prefs_init(lpr_document_prefs* prefs);
/* Returns 0 when no document is open. */
int lpr_canvas_document_prefs(lpr_canvas* canvas, lpr_document_prefs* out);

typedef enum lpr_file_state {
    LPR_FILE_UNCHANGED = 0,
    LPR_FILE_CHANGED = 1, /* its size or modification time differs: open it again to see the new version     */
    LPR_FILE_MISSING = 2, /* it is gone (what is open stays readable)                                         */
    LPR_FILE_UNKNOWN = 3  /* no document, or the file cannot be examined                                       */
} lpr_file_state;

/* Whether the open document's file changed since it was opened (check when the app comes back). */
lpr_file_state lpr_canvas_file_state(lpr_canvas* canvas);

/* ---- links ------------------------------------------------------------------------------------------ */

/* A tap on a link follows it: a place in the document is shown at once (LPR_EVENT_PAGE when the page
   changes); a web address or e-mail sends LPR_EVENT_LINK, and the shell asks before opening it. Links to
   other files, launches and scripts are not followed. */
/* The address of the last tapped link (UTF-8, NUL-terminated, cut to cap), forgotten once copied; with buf
   NULL or cap 0 it is only measured and kept. Returns the bytes it needs without the NUL; 0 when there is
   none. */
size_t lpr_canvas_take_link(lpr_canvas* canvas, char* buf, size_t cap);

/* ---- text selection (UI thread) --------------------------------------------------------------------- */

/* A long press (detected by the shell) at a point of the view, in pixels: selects the word there and turns
   the touch that is still down into a selection drag (it extends the selection instead of moving the page)
   until it lifts. Returns 1 when there was text there. Afterwards the canvas draws the selection with a
   handle at each end; dragging a handle moves that end, a tap elsewhere clears it, scrolling keeps it.
   A selection stays within one page. */
int lpr_canvas_select_at(lpr_canvas* canvas, float x_px, float y_px);
void lpr_canvas_select_clear(lpr_canvas* canvas);

typedef struct lpr_selection {
    uint32_t size;
    int active;
    int page;             /* 0-based                                                                  */
    int dragging;         /* a finger is extending it or moving a handle: wait to show actions         */
    float x0, y0, x1, y1; /* its bounds on screen, pixels (may lie off screen): to place the actions   */
} lpr_selection;

void lpr_selection_init(lpr_selection* selection);
void lpr_canvas_selection(lpr_canvas* canvas, lpr_selection* out);
/* The selected text (UTF-8, lines joined with spaces, NUL-terminated, cut to cap at a character). Returns the
   bytes it needs without the NUL; 0 when nothing is selected. */
size_t lpr_canvas_selection_text(lpr_canvas* canvas, char* buf, size_t cap);

/* ---- layers (optional content; UI thread) ---------------------------------------------------------- */

/* The layer panel as the document presents it: rows of layers and labels, nested. 0 when the document has no
   layers. A change is drawn at once; the pages being shown stay on screen until their new tiles come. */
int lpr_canvas_layer_rows(lpr_canvas* canvas);

typedef struct lpr_layer_row {
    uint32_t size;
    int layer; /* the layer, for lpr_canvas_set_layer_visible; -1 for a label                     */
    int depth; /* nesting, 0 at the top                                                           */
    int visible;
    int locked;     /* the document asks not to let the user change it                                  */
    char name[128]; /* UTF-8, cut at a character                                                       */
} lpr_layer_row;

void lpr_layer_row_init(lpr_layer_row* row);
/* Returns 1 when the row exists. */
int lpr_canvas_layer_row(lpr_canvas* canvas, int row, lpr_layer_row* out);
/* Turning a layer on may turn off others of its radio-button groups. */
void lpr_canvas_set_layer_visible(lpr_canvas* canvas, int layer, int visible);
/* Back to the document's default visibility. */
void lpr_canvas_reset_layers(lpr_canvas* canvas);

/* ---- comments (read-only) --------------------------------------------------------------------------- */

/* Comments are the document's notes and markup (highlights, shapes, stamps, free text…), each with the
   replies made to it; links, form fields and popups are not comments. They are collected on a worker, page
   by page in order, once asked for (lpr_canvas_comments_load); the list grows while it runs. A tap on a note,
   or on markup with something to read, marks it and sends LPR_EVENT_COMMENT. */
#define LPR_COMMENT_TAPPED (-1) /* as an index: the last comment tapped on a page */

typedef struct lpr_comments_state {
    uint32_t size;
    int active, done;
    int count;
    int pages_scanned;
} lpr_comments_state;

void lpr_comments_state_init(lpr_comments_state* state);
void lpr_canvas_comments_load(lpr_canvas* canvas);
void lpr_canvas_comments_state(lpr_canvas* canvas, lpr_comments_state* out);

typedef struct lpr_comment {
    uint32_t size;
    int page; /* 0-based                                                                       */
    int replies;
    int has_color;
    uint32_t color;   /* 0xRRGGBB                                                                      */
    char type[32];    /* "Text" (a note), "Highlight", "FreeText", "Ink", …                            */
    char author[128]; /* strings UTF-8, cut at a character; "" when not given                          */
    char subject[128];
    char date[24];  /* "2024-01-31 12:00" (as written in the file when it cannot be read)            */
    char state[32]; /* the last review state set by a reply: "Accepted", "Completed", …; "" if none  */
} lpr_comment;

void lpr_comment_init(lpr_comment* comment);
/* Returns 1 when the comment exists. */
int lpr_canvas_comment(lpr_canvas* canvas, int index, lpr_comment* out);

typedef struct lpr_comment_reply {
    uint32_t size;
    char author[128];
    char date[24];
} lpr_comment_reply;

void lpr_comment_reply_init(lpr_comment_reply* reply);
int lpr_canvas_comment_reply(lpr_canvas* canvas, int index, int reply, lpr_comment_reply* out);
/* The text of a comment (reply -1) or of one of its replies (UTF-8, NUL-terminated, cut to cap at a
   character). Returns the bytes it needs without the NUL. */
size_t lpr_canvas_comment_text(lpr_canvas* canvas, int index, int reply, char* buf, size_t cap);
/* Goes to a comment and marks it on its page; the mark stays until lpr_canvas_comment_unmark. */
void lpr_canvas_comment_show(lpr_canvas* canvas, int index);
void lpr_canvas_comment_unmark(lpr_canvas* canvas);

/* ---- search (any thread) --------------------------------------------------------------------------- */

typedef struct lpr_search_options {
    uint32_t size;
    int match_case;       /* default 0                                                                  */
    int match_diacritics; /* default 0: "e" also finds "é"                                              */
    int whole_word;       /* default 0                                                                  */
} lpr_search_options;

void lpr_search_options_init(lpr_search_options* options);
/* Searches the open document for query (UTF-8) on a worker thread, from the page being read to the end and
   then from the first page round to it; matches are numbered in that order. Replaces any search. Matches are
   highlighted on the pages as they are found. options may be NULL. The shell reads the progress with
   lpr_canvas_search_state while it runs (there is no event). */
lpr_status lpr_canvas_search(lpr_canvas* canvas, const char* query, const lpr_search_options* options);
/* Stops the search and removes its highlights. Opening another document does it too. */
void lpr_canvas_search_clear(lpr_canvas* canvas);

typedef struct lpr_search_state {
    uint32_t size;
    int active;         /* a search was started and not cleared                                          */
    int done;           /* every page has been searched                                                  */
    int count;          /* matches found so far                                                          */
    int pages_searched; /* pages searched so far                                                         */
    int current;        /* the match shown, -1 for none                                                  */
} lpr_search_state;

void lpr_search_state_init(lpr_search_state* state);
void lpr_canvas_search_state(lpr_canvas* canvas, lpr_search_state* out);

typedef struct lpr_search_match {
    uint32_t size;
    int page;          /* 0-based                                                                       */
    char snippet[256]; /* the line around the match, UTF-8, "…" where cut                               */
    int match_offset;  /* the match in the snippet, bytes                                               */
    int match_length;
} lpr_search_match;

void lpr_search_match_init(lpr_search_match* match);
lpr_status lpr_canvas_search_get(lpr_canvas* canvas, int index, lpr_search_match* out);
/* Makes a match the current one (highlighted more strongly) and shows it. */
void lpr_canvas_search_show(lpr_canvas* canvas, int index);
/* The next (direction > 0) or previous match, wrapping round, shown; with no current match the first one
   from the page being read. Returns its index, -1 when there is none (yet). */
int lpr_canvas_search_step(lpr_canvas* canvas, int direction);

/* ---- contents (any thread) ------------------------------------------------------------------------- */

/* A section of the outline. Strings are UTF-8 and live as long as the outline. */
typedef struct lpr_outline_item {
    uint32_t size;
    const char* title;
    const char* label; /* the target page's label ("iv", "A-3") or number ("12"); "" when none            */
    int depth;         /* 0 at the top level                                                             */
    int parent;        /* index of the parent item, -1 at the top level                                  */
    int child_count;   /* children follow their parent directly (pre-order)                              */
    int open;          /* shown expanded by default                                                      */
    int page;          /* target page, 0-based; -1 when the item leads nowhere in this document          */
    float y;           /* target below the top of the page, 0..1 of its height                           */
} lpr_outline_item;

typedef struct lpr_outline lpr_outline;

/* A copy of the open document's outline, owned by the caller; empty when the document has none. */
lpr_status lpr_canvas_outline(lpr_canvas* canvas, lpr_outline** out);
void lpr_outline_close(lpr_outline* outline);
int lpr_outline_count(const lpr_outline* outline);
void lpr_outline_item_init(lpr_outline_item* item);
lpr_status lpr_outline_get(const lpr_outline* outline, int index, lpr_outline_item* out);
/* The item of the section being read: the last target before the reading point (a quarter down the screen
   when continuous, the end of the page on screen when paged). -1 before the first section, or when the
   outline belongs to another document. */
int lpr_canvas_outline_current(lpr_canvas* canvas, const lpr_outline* outline);

typedef struct lpr_canvas_display {
    uint32_t size;
    int epaper;              /* final content only, no motion; frames carry a screen update kind          */
    int full_refresh_every;  /* e-paper: quality updates between full refreshes; 0 = never                */
    int full_refresh_flash;  /* e-paper without a panel interface: a full refresh shows one black frame,
                                then the page (the panel redraws every pixel and clears ghosting)        */
    float text_darkness;     /* 0 = as rendered, up to 3 = darkest (thin lines and grey text darker)      */
    float saturation;        /* 1 = as rendered; above 1 for colour e-paper                               */
    int preview_interval_ms; /* e-paper: least time between previews while fingers move; 0 = default    */
    uint32_t background;     /* 0xAARRGGBB around the pages (a dark theme); 0 = the light default         */
    int night;               /* pages drawn dark: lightness inverted, hues kept, images as they are       */
    uint32_t paper;          /* 0xRRGGBB the pages' white becomes (sepia, for example); 0 = white         */
    int color_panel;         /* colour e-paper: colours strengthened for the panel's filter, colour shared
                                by each 2x2 block (pixels keep their own lightness)                       */
} lpr_canvas_display;

void lpr_canvas_display_init(lpr_canvas_display* display);
void lpr_canvas_set_display(lpr_canvas* canvas, const lpr_canvas_display* display);
/* Presents the screen again; full: clear ghosting on e-paper (after a menu closes, or on request). */
void lpr_canvas_refresh(lpr_canvas* canvas, int full);

/* Memory pressure (Android onTrimMemory, iOS memory warnings): frees what the screen does not show. level 1
   (moderate, or the app is in the background) keeps a small engine cache, level 2 (critical) none. GPU tiles
   off screen go at the next frame. May wait for a tile render to finish: not from the UI thread. */
void lpr_canvas_trim(lpr_canvas* canvas, int level);

/* ---- compositor thread ---------------------------------------------------------------------------- */

/* With the OpenGL ES 3 context current: creates the GPU resources. */
lpr_status lpr_canvas_gpu_attach(lpr_canvas* canvas);
/* Apple platforms: draws into the CAMetalLayer given (a CAMetalLayer*, retained by the caller while
   attached). Each presented frame is committed and shown by lpr_canvas_draw itself. */
lpr_status lpr_canvas_gpu_attach_metal(lpr_canvas* canvas, void* metal_layer);
/* With the context still current, or after it was lost (then GPU objects are only forgotten). */
void lpr_canvas_gpu_detach(lpr_canvas* canvas, int context_lost);
void lpr_canvas_resize(lpr_canvas* canvas, int width_px, int height_px);
/* Screen update kinds for e-paper panels; LPR_UPDATE_NORMAL on other screens. */
typedef enum lpr_update {
    LPR_UPDATE_NORMAL = 0,
    LPR_UPDATE_FAST = 1,    /* a preview while fingers move: speed over quality                          */
    LPR_UPDATE_QUALITY = 2, /* final content, partial update without a flash                             */
    LPR_UPDATE_FULL = 3     /* final content with a full refresh that clears ghosting                    */
} lpr_update;

/* Bits returned by lpr_canvas_draw. */
#define LPR_DRAW_AGAIN 1u   /* call again at the next vsync (animation, preview, tiles to upload)          */
#define LPR_DRAW_PRESENT 2u /* a frame was drawn: present it; otherwise leave the screen as it is          */
/* The update kind of a presented frame, from the bits lpr_canvas_draw returned. */
lpr_update lpr_canvas_draw_update(unsigned draw_result);

/* Runs the compositor for the vsync time given (nanoseconds, monotonic): uploads finished tiles and
   draws a frame when one should be shown. Returns LPR_DRAW_* bits. */
unsigned lpr_canvas_draw(lpr_canvas* canvas, int64_t frame_time_ns);

/* ---- input (UI thread) ---------------------------------------------------------------------------- */

/* The pointers that are down after a touch event, in pixels of the canvas; count 0 when the last one
   went up. cancelled: the system took the gesture (no fling). */
void lpr_canvas_touch(lpr_canvas* canvas, int count, const int32_t* ids, const float* xy, int64_t time_ns,
                      int cancelled);

/* ---- ink (UI thread) ------------------------------------------------------------------------------
 * With a tool chosen, the stylus draws (or erases) and fingers still move and zoom the pages: the shell sends
 * stylus events to lpr_canvas_stylus and fingers to lpr_canvas_touch (or fingers to lpr_canvas_stylus too
 * when the reader draws with a finger). A stroke becomes an ink annotation of the page it started on when
 * the stylus lifts; it stays on screen while the page is drawn again with it. Edits are kept in the document
 * until saved; undo and redo cover the strokes and erasures of the session. */

typedef enum lpr_tool {
    LPR_TOOL_NONE = 0,
    LPR_TOOL_PEN = 1,         /* opaque, width follows pressure                                          */
    LPR_TOOL_HIGHLIGHTER = 2, /* translucent, multiplied over the page, even width                       */
    LPR_TOOL_ERASER = 3       /* removes the ink annotations it touches                                  */
} lpr_tool;

typedef struct lpr_ink_style {
    uint32_t size;
    uint32_t color; /* 0xRRGGBB                                                                         */
    float width;    /* points at zoom 1 (at full pressure for the pen)                                  */
    float opacity;  /* 0..1                                                                             */
} lpr_ink_style;

/* The defaults of a tool: black 1.5 pt pen, yellow 12 pt highlighter at 0.35. */
void lpr_ink_style_init(lpr_ink_style* style, lpr_tool tool);
/* style may be NULL: the tool's defaults. */
void lpr_canvas_set_tool(lpr_canvas* canvas, lpr_tool tool, const lpr_ink_style* style);

typedef enum lpr_stylus_phase {
    LPR_STYLUS_DOWN = 0,
    LPR_STYLUS_MOVE = 1,
    LPR_STYLUS_UP = 2,
    LPR_STYLUS_CANCEL = 3
} lpr_stylus_phase;
/* One sample of the stylus, in pixels of the canvas. pressure 0..1, or a negative value when the device has
   none. eraser: the stylus's eraser end or button erases whatever the tool. Without a tool it does nothing
   and returns 0; returns 1 when the event was taken. */
int lpr_canvas_stylus(lpr_canvas* canvas, lpr_stylus_phase phase, float x, float y, float pressure, int eraser,
                      int64_t time_ns);

enum {
    LPR_EDIT_CAN_UNDO = 1,
    LPR_EDIT_CAN_REDO = 2,
    LPR_EDIT_DIRTY = 4,    /* edits not saved yet                                                         */
    LPR_EDIT_READ_ONLY = 8 /* the document takes no edits (encrypted or damaged): strokes are not kept     */
};
enum { LPR_EDIT_ERROR_READ_ONLY = 1, LPR_EDIT_ERROR_FAILED = 2 };
unsigned lpr_canvas_edit_state(lpr_canvas* canvas);
void lpr_canvas_undo(lpr_canvas* canvas);
void lpr_canvas_redo(lpr_canvas* canvas);
/* Saves the edits as an incremental update (the file's bytes stay as they were, the edits are appended).
   path: the file the document came from (appended in place) or another one (a whole copy). fd: open for
   reading and writing; append 1 when it is the file the document came from, else the whole file is written
   from offset 0. Waits for edits still pending. */
lpr_status lpr_canvas_save(lpr_canvas* canvas, const char* path);
lpr_status lpr_canvas_save_fd(lpr_canvas* canvas, int fd, int append);

/* ---- diagnostics (developer overlay) -------------------------------------------------------------- */

typedef struct lpr_canvas_stats {
    uint32_t size;
    float frame_ms_last;   /* time spent in the last lpr_canvas_draw, less any wait for a free buffer  */
    float frame_ms_p95;    /* over the last 120 frames                                                 */
    float interval_ms_p95; /* time between consecutive frames while animating, last 120 frames         */
    int frames;            /* frames drawn since the document opened                                   */
    int janky_frames;      /* frames whose interval exceeded 1.5 times the median interval             */
    int tiles_cached;      /* tiles held on the GPU                                                    */
    int64_t cache_bytes;
    int tiles_queued; /* waiting for a worker                                                     */
    int tiles_rendering;
    int tiles_rendered;     /* since the document opened                                                */
    float render_ms_avg;    /* per tile, workers' wall time                                             */
    float upload_ms_last;   /* uploads in the last frame                                                */
    int pages_loaded;       /* engine pages held                                                        */
    float zoom;             /* device pixels per point                                                  */
    int first_visible_page; /* 0-based                                                                  */
    int level;              /* tile level drawn sharp                                                   */
    int presents;           /* frames presented since the document opened                               */
    int full_refreshes;     /* of which full refreshes (e-paper)                                        */
    float settle_ms_last;   /* e-paper: from the end of input to the final frame, last time             */
    float load_percent;     /* the page being loaded: compressed bytes read, 0..100                     */
} lpr_canvas_stats;

void lpr_canvas_stats_init(lpr_canvas_stats* stats);
void lpr_canvas_get_stats(lpr_canvas* canvas, lpr_canvas_stats* out);

#ifdef __cplusplus
}
#endif

#endif /* LAMINAPDF_READER_CANVAS_H */
