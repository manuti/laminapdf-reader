// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "laminapdf_reader/canvas.h"

#include <laminapdf/laminapdf.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "backend.h"
#include "camera.h"
#include "canvas_internal.h"
#include "comments.h"
#include "core_internal.h"
#include "ink.h"
#include "layout.h"
#include "page_units.h"
#include "pages.h"
#include "search.h"

using namespace lpr::canvas;

namespace {

constexpr uint32_t kBackground = 0xFFE7EAEF;        // around the pages
constexpr uint32_t kEpaperBackground = 0xFFFFFFFF;  // e-paper: no grey band to flash
constexpr uint32_t kNightPaper = 0xFF000000;        // white under night mode (lightness inverted)
constexpr uint32_t kHit = 0x73FFD400;               // search matches (45 % yellow)
constexpr uint32_t kCurrentHit = 0x8CFF8C00;        // the match shown (55 % orange)
constexpr uint32_t kSelection = 0x471D5BD6;         // selected text (28 % accent)
constexpr uint32_t kMarked = 0x2E1D5BD6;            // the comment being read (18 % accent), with an outline
constexpr uint32_t kMarkedEdge = 0xFF1D5BD6;
constexpr uint32_t kHandle = 0xFF1D5BD6;  // selection handles
constexpr double kKnobDp = 8;             // a handle's knob, below the line
constexpr double kHandleReachDp = 28;     // a finger this close to a knob takes the handle
constexpr double kSelectTolerance = 8;    // page units around a long press that still find text
constexpr double kLinkSlopDp =
    6;  // links answer a little outside their area                // a page whose tiles are not ready
constexpr size_t kTrimEngineBytes = size_t(16) << 20;  // decoded images kept per document under pressure
constexpr double kUploadBudgetMs = 2.5;                // at least one tile per frame is uploaded
constexpr double kWaitUploadBudgetMs = 40;             // e-paper at rest, page not final: nothing moves on screen
constexpr int kStatsWindow = 120;
constexpr int64_t kPreviewIntervalNs = 60'000'000;   // e-paper default: at most ~16 previews a second
constexpr int64_t kSettleTimeoutNs = 2'000'000'000;  // e-paper: show what is ready if tiles take longer
constexpr float kDarknessGamma = 0.45f;              // gamma added per step of text darkness
constexpr int64_t kFlashNs = 200'000'000;            // e-paper: how long the black frame of a flash stays
constexpr uint32_t kFlash = 0xFF000000;

double seconds(int64_t ns) {
    return double(ns) / 1e9;
}

double msSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

float percentile(std::vector<float> v, double p) {
    if (v.empty()) return 0;
    const size_t i = std::min(v.size() - 1, size_t(p * double(v.size())));
    std::nth_element(v.begin(), v.begin() + long(i), v.end());
    return v[i];
}

// A tile of the engine view, uploaded: where it goes in layout units (points at zoom 1).
struct GpuTile {
    uint32_t texture = 0;
    int64_t bytes = 0;
    int page = -1;
    Rect area;
    // What the view's place for the tile is off by: a tile drawn while its page moved comes with the place it had
    // when it was begun, and the view moves it on from there.
    double dx = 0, dy = 0;
};

// What a presented frame showed, to tell whether the screen is out of date.
struct ViewKey {
    double x = 0, y = 0, zoom = 0;
    int width = 0, height = 0, page = -1;
    bool paged = false;
    bool operator==(const ViewKey&) const = default;
};

}  // namespace

// The text selection: characters first..last of one page, its line rectangles as fractions of the page.
struct Selection {
    enum class Drag { None, Extend, Start, End };
    bool active = false;
    int page = -1;
    int first = 0, last = 0;
    int wordFirst = 0, wordLast = 0;  // the word the long press chose: an extending drag keeps it
    lp_text* text = nullptr;          // of that page, owned
    std::vector<Rect> rects;
    Drag drag = Drag::None;
    size_t lastCount = 0;  // pointers down at the previous touch
    double tapX = 0, tapY = 0, tapT = 0;
    bool tapMoved = false;
    double grabDx = 0, grabDy = 0;  // from the end of the line a handle was taken by to the finger
};

// A stroke of ink: its points in page units (the annotation's own space), and its /NM while it is in the
// document (empty once removed).
struct InkRecord {
    int page = -1;
    lpr_tool tool = LPR_TOOL_PEN;
    lpr_ink_style style{};
    std::vector<InkPoint> points;
    std::string id;
    bool told = false;  // the view has been updated since the edit: drawn on top until the screen is complete
};

// One step of undo: a stroke added, or one removed.
struct InkEdit {
    bool added = true;
    std::shared_ptr<InkRecord> ink;
};

// The stroke under the stylus (page units), or the eraser's last point.
struct InkLive {
    bool active = false, erasing = false;
    lpr_tool tool = LPR_TOOL_PEN;
    lpr_ink_style style{};
    InkRecord stroke;
    double lastX = 0, lastY = 0;  // screen pixels of the last sample kept
};

struct lpr_canvas {
    lpr_core* core = nullptr;
    lpr_canvas_options options{};
    lp_document* doc = nullptr;
    std::vector<PageSpec> pages;
    Layout layout;
    LayoutOptions layoutOptions;  // under docMutex
    std::unique_ptr<PageStore> pageStore;
    // The engine view: which tiles exist, renders them, keeps them within the memory budget. Called with
    // docMutex held (one thread at a time, as it asks). Made with the document, and again after memory
    // pressure or a lost GPU context (its tiles were the GPU's).
    lp_view* view = nullptr;
    bool viewLayoutDirty = false, viewRenderDirty = false;  // docMutex
    // Compositor: the page look the view draws with.
    bool renderNight = false;
    uint32_t renderPaper = 0xFFFFFF;
    bool renderPanel = false;
    std::atomic<bool> viewRecreate{false};

    // Document, pages and layout change only when a document is opened, under docMutex; the compositor holds
    // it for a whole frame. Lock order: docMutex, then inputMutex.
    mutable std::mutex docMutex;
    uint64_t docGeneration = 0, drawnGeneration = 0;

    // Camera, gestures and display settings: written on the UI thread, read on the compositor thread.
    std::mutex inputMutex;
    Camera camera;
    lpr_canvas_display display{};
    bool refreshWanted = false, fullWanted = false;

    // Compositor thread only.
    std::unique_ptr<Backend> backend;
    std::unordered_map<uint64_t, GpuTile> gpu;  // by the view's tile id
    // Tiles drawn before the way pages are drawn changed (a layer): shown under the new ones until those
    // cover the screen, so that the page does not go blank.
    std::vector<GpuTile> stale;
    // Where the pages were when the view was last told (the places of the tiles above): a new layout moves the
    // tiles with their pages.
    std::vector<Rect> placedPages;
    std::deque<std::vector<Rect>> pastPlaces;  // the places before, newest first (a few layouts)
    int64_t gpuBytes = 0;
    uint64_t frame = 0;
    // Memory pressure: the screen's pages (render thread writes, trim reads).
    std::mutex shownMutex;
    std::unordered_set<int> shownPages;
    int64_t lastFrameNs = 0;
    std::array<float, kStatsWindow> frameMs{}, intervalMs{};
    int statsCount = 0, intervalCount = 0, janky = 0;
    float uploadMsLast = 0;
    double zoom = 1;
    int firstVisible = 0, level = 0;
    // Presentation (e-paper decides when a frame reaches the screen).
    ViewKey presented;
    bool presentedAny = false, presentedFast = false, presentedComplete = false, timedOut = false;
    int64_t lastPresentNs = 0, settleStartNs = 0, flashUntilNs = 0;
    int qualitySinceFull = 0, presents = 0, fullRefreshes = 0;
    float settleMsLast = 0;

    std::mutex statsMutex;  // guards the copies read by lpr_canvas_get_stats
    lpr_canvas_stats published{};

    // Search: its worker stops before the document closes.
    std::unique_ptr<Search> search;
    // Links: the one a tap hit (inputMutex), and the last web address tapped for the shell (linkMutex).
    PageLink tapped;
    bool tappedComment = false;  // inputMutex: the tap was on a comment (in pendingComment once followed)
    Comment tappedNote;          // inputMutex
    Comment pendingComment;      // linkMutex: the last tapped comment, for the shell
    std::unique_ptr<Comments> comments;
    int markedPage = -1;  // inputMutex: the comment shown on its page
    Rect markedArea;
    Selection selection;          // inputMutex
    lp_layers* layers = nullptr;  // docMutex; null when the document has none
    // docMutex: the reader changed a layer. Until then pages are drawn as the document says without passing
    // the layers, which lets the view keep its tiles on disk (a layer selection cannot be part of the key).
    bool layersChanged = false;
    std::mutex linkMutex;
    std::string pendingUri;

    // Ink. inputMutex: the tool and the stroke being drawn. docMutex: the edits (made on the UI thread with
    // docMutex held), undo and redo, the strokes drawn over their page until it is drawn again with them, and
    // the tiles of edited pages, kept over the new ones until those cover the screen (no flash of a preview).
    lpr_tool tool = LPR_TOOL_NONE;
    lpr_ink_style inkStyle{};
    InkLive live;
    std::vector<std::shared_ptr<InkRecord>> inkShown;
    std::unordered_map<std::string, std::shared_ptr<InkRecord>> inks;  // strokes of this session, by /NM
    std::vector<InkEdit> undo, redo;
    std::vector<int> editedPages;  // edited since the last frame: the frame keeps their tiles in 'edited'
    std::vector<GpuTile> edited;   // compositor thread
    bool readOnly = false;
    // The ink annotations of one page, for the eraser: reloaded when the page's generation changes.
    int inkPage = -1;
    uint64_t inkPageGeneration = 0;
    std::vector<std::pair<std::string, Rect>> inkPageAnnots;  // /NM and rectangle in page units
};

struct lpr_outline {
    struct Item {
        std::string title, label;
        int depth = 0, parent = -1, childCount = 0, open = 0, page = -1;
        float y = 0;
    };
    std::vector<Item> items;
    uint64_t generation = 0;  // of the document it came from
};

namespace {

void closeDocument(lpr_canvas* c) {
    if (c->search) c->search->stop();
    if (c->comments) c->comments->stop();
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        if (c->selection.text) lp_text_close(c->selection.text);
        c->selection = Selection{};
        c->markedPage = -1;
        c->tappedComment = false;
        c->live = InkLive{};
    }
    c->inkShown.clear();
    c->editedPages.clear();
    c->inks.clear();
    c->undo.clear();
    c->redo.clear();
    c->readOnly = false;
    c->inkPage = -1;
    c->inkPageAnnots.clear();
    {
        std::lock_guard<std::mutex> lock(c->linkMutex);
        c->pendingComment = Comment{};
        c->pendingUri.clear();
    }
    if (c->view) lp_view_destroy(c->view);  // before the layers it draws with
    c->view = nullptr;
    c->pageStore->setDocument(nullptr, {});
    if (c->layers) lp_layers_close(c->layers);
    c->layers = nullptr;
    c->layersChanged = false;
    if (c->doc) lp_document_close(c->doc);
    c->doc = nullptr;
    c->pages.clear();
}

// docMutex held. The document must be set.
void createView(lpr_canvas* c) {
    if (c->view) lp_view_destroy(c->view);
    c->view = nullptr;
    if (!c->doc) return;
    lp_view_options o;
    lp_view_options_init(&o);
    o.threads = c->options.threads;
    o.tile_size = c->options.tile_size;
    o.memory_budget = size_t(c->options.cache_bytes);
    o.wake = c->options.wake;
    o.user = c->options.wake_user;
    if (lp_view_create(c->doc, &o, &c->view) != LP_OK) c->view = nullptr;
    c->viewLayoutDirty = c->viewRenderDirty = true;
    c->placedPages.clear();
    c->pastPlaces.clear();
}

lpr_status adopt(lpr_canvas* c, lp_document* doc) {
    std::vector<PageSpec> pages;
    std::vector<double> widths, heights;
    lp_document_info info;
    lp_document_info_init(&info);
    lp_document_get_info(doc, &info);
    if (!info.pages_complete) lp_document_complete_pages(doc);
    lp_document_get_info(doc, &info);
    for (int i = 0; i < info.page_count; ++i) {
        PageSpec s{};
        lp_page_box_init(&s.box);
        if (lp_document_page_box(doc, i, &s.box) != LP_OK) {
            s.box.x0 = 0, s.box.y0 = 0, s.box.x1 = 612, s.box.y1 = 792;
        }
        const double w = std::abs(s.box.x1 - s.box.x0), h = std::abs(s.box.y1 - s.box.y0);
        const bool turned = s.box.rotate == 90 || s.box.rotate == 270;
        s.width = std::max(1.0, turned ? h : w);
        s.height = std::max(1.0, turned ? w : h);
        widths.push_back(s.width);
        heights.push_back(s.height);
        pages.push_back(s);
    }
    {
        std::lock_guard<std::mutex> docLock(c->docMutex);
        closeDocument(c);
        c->doc = doc;
        c->pages = pages;
        {
            std::lock_guard<std::mutex> lock(c->inputMutex);
            c->layout.set(widths, heights, c->layoutOptions);
            c->camera.setLayout(&c->layout);
            c->camera.goToPage(0);
            if (c->camera.paged())
                c->camera.fitPage();
            else
                c->camera.fitWidth();
            c->fullWanted = true;  // a new document clears the panel
        }
        if (lp_document_layers(doc, &c->layers) != LP_OK || lp_layers_count(c->layers) == 0) {
            if (c->layers) lp_layers_close(c->layers);
            c->layers = nullptr;
        }
        c->pageStore->setDocument(doc, std::move(pages));
        createView(c);
        ++c->docGeneration;  // the compositor drops the previous document's tiles
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    return LPR_OK;
}

void destroyTextures(lpr_canvas* c) {
    if (c->backend) {
        for (auto& [id, t] : c->gpu) c->backend->destroyTexture(t.texture);
        for (GpuTile& t : c->stale) c->backend->destroyTexture(t.texture);
        for (GpuTile& t : c->edited) c->backend->destroyTexture(t.texture);
    }
    c->gpu.clear();
    c->stale.clear();
    c->edited.clear();
    c->gpuBytes = 0;
}

// Takes ready tiles and uploads them within the budget; returns how many. *more: some may still be ready.
size_t uploadTiles(lpr_canvas* c, double budgetMs, bool* more = nullptr) {
    const auto start = std::chrono::steady_clock::now();
    size_t n = 0;
    if (more) *more = false;
    while (c->view) {
        if (msSince(start) >= budgetMs) {
            if (more) *more = true;
            break;
        }
        lp_view_tile t;
        if (lp_view_take_ready(c->view, &t, 1) != 1) break;
        ++n;
        const uint32_t tex = c->backend ? c->backend->createTexture(t.pixel_width, t.pixel_height, t.pixels) : 0;
        lp_view_free_pixels(c->view, t.id);
        if (!tex) continue;
        auto [it, inserted] = c->gpu.try_emplace(t.id);
        if (!inserted) {
            c->backend->destroyTexture(it->second.texture);
            c->gpuBytes -= it->second.bytes;
        }
        it->second = {tex, int64_t(t.pixel_width) * t.pixel_height * 4, t.page, Rect{t.x, t.y, t.width, t.height}};
        // A tile lies inside its page. One outside was begun before the page moved (same size, or the view would
        // have dropped it): where it lies in a place the page had says where it belongs now.
        GpuTile& g = it->second;
        auto inside = [](const Rect& r, const Rect& p) {
            constexpr double e = 0.5;
            return r.x >= p.x - e && r.y >= p.y - e && r.right() <= p.right() + e && r.bottom() <= p.bottom() + e;
        };
        if (g.page >= 0 && g.page < c->layout.count() && !inside(g.area, c->layout.page(g.page))) {
            const Rect& now = c->layout.page(g.page);
            for (const auto& past : c->pastPlaces) {
                if (size_t(g.page) >= past.size()) continue;
                const Rect& was = past[size_t(g.page)];
                if (std::abs(was.w - now.w) > 0.5 || std::abs(was.h - now.h) > 0.5 || !inside(g.area, was)) continue;
                g.dx = now.x - was.x;
                g.dy = now.y - was.y;
                g.area.x += g.dx;
                g.area.y += g.dy;
                break;
            }
        }
        c->gpuBytes += it->second.bytes;
    }
    c->uploadMsLast = float(msSince(start));
    return n;
}

// Drops the tiles the view evicted.
void takeEvicted(lpr_canvas* c) {
    if (!c->view) return;
    uint64_t ids[64];
    for (;;) {
        const int n = lp_view_take_evicted(c->view, ids, 64);
        for (int i = 0; i < n; ++i) {
            auto it = c->gpu.find(ids[i]);
            if (it == c->gpu.end()) continue;  // already moved to the stale ones
            if (c->backend) c->backend->destroyTexture(it->second.texture);
            c->gpuBytes -= it->second.bytes;
            c->gpu.erase(it);
        }
        if (n < 64) return;
    }
}

// frameMs < 0: nothing was presented (uploads only); the frame times are left alone.
void publishStats(lpr_canvas* c, float frameMs) {
    if (frameMs >= 0) {
        c->frameMs[size_t(c->statsCount % kStatsWindow)] = frameMs;
        ++c->statsCount;
    }
    const int nf = std::min(c->statsCount, kStatsWindow), ni = std::min(c->intervalCount, kStatsWindow);
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    s.frame_ms_last = frameMs >= 0 ? frameMs : c->published.frame_ms_last;
    s.frame_ms_p95 = percentile(std::vector<float>(c->frameMs.begin(), c->frameMs.begin() + nf), 0.95);
    s.interval_ms_p95 = percentile(std::vector<float>(c->intervalMs.begin(), c->intervalMs.begin() + ni), 0.95);
    s.frames = c->statsCount;
    s.janky_frames = c->janky;
    s.tiles_cached = int(c->gpu.size());
    s.cache_bytes = c->gpuBytes;
    lp_view_stats vs;
    lp_view_stats_init(&vs);
    if (c->view) lp_view_get_stats(c->view, &vs);
    s.tiles_queued = vs.queued - vs.held_back;  // held back by the budget or by motion: not waiting for a worker
    s.tiles_rendering = vs.rendering;
    s.tiles_rendered = int(vs.rendered);
    s.render_ms_avg = float(vs.render_ms);
    s.upload_ms_last = c->uploadMsLast;
    s.pages_loaded = c->pageStore->loaded();
    s.zoom = float(c->zoom);
    s.first_visible_page = c->firstVisible;
    s.level = c->level;
    s.presents = c->presents;
    s.full_refreshes = c->fullRefreshes;
    s.settle_ms_last = c->settleMsLast;
    s.load_percent = float(vs.load_percent);
    std::lock_guard<std::mutex> lock(c->statsMutex);
    c->published = s;
}

void noteInterval(lpr_canvas* c, int64_t now, bool animating) {
    if (c->lastFrameNs && animating) {
        const float ms = float(double(now - c->lastFrameNs) / 1e6);
        if (ms > 0 && ms < 1000) {
            const int ni = std::min(c->intervalCount, kStatsWindow);
            if (ni >= 10) {
                const float median =
                    percentile(std::vector<float>(c->intervalMs.begin(), c->intervalMs.begin() + ni), 0.5);
                if (ms > 1.5f * median) ++c->janky;
            }
            c->intervalMs[size_t(c->intervalCount % kStatsWindow)] = ms;
            ++c->intervalCount;
        }
    }
    c->lastFrameNs = animating ? now : 0;
}

// Runs a camera command on the UI thread, then asks for a frame and reports a page change.
template <typename F>
void command(lpr_canvas* c, F&& f) {
    int before, after;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        before = c->camera.page();
        f(c->camera);
        after = c->camera.page();
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (after != before && c->options.event) c->options.event(c->options.event_user, LPR_EVENT_PAGE, after);
}

}  // namespace

namespace {
// Ink on screen (defined with the ink commands below).
void keepEditedTiles(lpr_canvas* c, int page);
void drawInk(lpr_canvas* c, const InkRecord& r, const Rect& view, double z, bool night, uint32_t paper);
}  // namespace

extern "C" {

void lpr_canvas_options_init(lpr_canvas_options* o) {
    if (!o) return;
    std::memset(o, 0, sizeof *o);
    o->size = sizeof *o;
}

void lpr_canvas_layout_init(lpr_canvas_layout* l) {
    if (!l) return;
    std::memset(l, 0, sizeof *l);
    l->size = sizeof *l;
    l->cover_alone = 1;
}

void lpr_canvas_set_layout(lpr_canvas* c, const lpr_canvas_layout* l) {
    if (!c || !l || l->size < sizeof *l) return;
    LayoutOptions o;
    o.horizontal = l->horizontal != 0;
    o.spreads = l->spreads != 0;
    o.coverAlone = l->cover_alone != 0;
    o.rightToLeft = l->right_to_left != 0;
    {
        std::lock_guard<std::mutex> docLock(c->docMutex);
        c->layoutOptions = o;
        std::vector<double> widths, heights;
        for (const PageSpec& s : c->pages) {
            widths.push_back(s.width);
            heights.push_back(s.height);
        }
        std::lock_guard<std::mutex> lock(c->inputMutex);
        // Where reading is, within its page too: a point read just now (the place a document reopened at, before
        // the layout it asks for applies) is kept, not only its page, which with spreads is the pair's first.
        double y = 0;
        const int page = c->camera.readingPoint(&y);
        c->layout.set(std::move(widths), std::move(heights), o);
        if (c->layout.count() > 0) c->camera.relayout(page, y);
        c->refreshWanted = true;
        c->viewLayoutDirty = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_display_init(lpr_canvas_display* d) {
    if (!d) return;
    std::memset(d, 0, sizeof *d);
    d->size = sizeof *d;
    d->full_refresh_every = 8;
    d->saturation = 1;
}

void lpr_canvas_set_display(lpr_canvas* c, const lpr_canvas_display* d) {
    if (!c || !d || d->size < sizeof(lpr_canvas_display)) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        const bool wasEpaper = c->display.epaper != 0;
        c->display = *d;
        c->display.text_darkness = std::clamp(d->text_darkness, 0.f, 3.f);
        c->display.saturation = std::clamp(d->saturation > 0 ? d->saturation : 1.f, 0.f, 3.f);
        c->display.full_refresh_every = std::max(0, d->full_refresh_every);
        // E-paper: no motion. Every update must be final content, so no fling and no zoom animation.
        c->camera.flingEnabled = !d->epaper;
        c->camera.zoomDuration = d->epaper ? 0 : 0.22;
        c->camera.tapMenu = d->epaper != 0;  // the reading menu must open in continuous mode too
        c->refreshWanted = true;
        if (wasEpaper != (d->epaper != 0)) c->fullWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_refresh(lpr_canvas* c, int full) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        c->refreshWanted = true;
        if (full) c->fullWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_trim(lpr_canvas* c, int level) {
    if (!c || level <= 0) return;
    std::unordered_set<int> pages;
    {
        std::lock_guard<std::mutex> lock(c->shownMutex);
        pages = c->shownPages;
    }
    c->pageStore->trim(pages);
    lp_context_trim(lpr_core_engine(c->core), level >= 2 ? 0 : kTrimEngineBytes);
    // Strong pressure: every tile goes; the view starts again with the screen (previews come back first).
    if (level >= 2) c->viewRecreate = true;
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_set_paged(lpr_canvas* c, int paged) {
    if (c) command(c, [&](Camera& cam) { cam.setPaged(paged != 0); });
}

void lpr_canvas_set_tap_turns(lpr_canvas* c, int on) {
    if (!c) return;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    c->camera.tapTurns = on != 0;
}

void lpr_canvas_turn(lpr_canvas* c, int delta) {
    if (c) command(c, [&](Camera& cam) { cam.turn(delta); });
}

void lpr_canvas_go_to_page(lpr_canvas* c, int page) {
    if (c) command(c, [&](Camera& cam) { cam.goToPage(page); });
}

void lpr_canvas_zoom_at(lpr_canvas* c, float factor, float x, float y) {
    if (!c || !(factor > 0) || !std::isfinite(x) || !std::isfinite(y)) return;
    command(c, [&](Camera& cam) {
        cam.stop();
        cam.zoomAround(factor, x, y);
    });
}

void lpr_canvas_scroll(lpr_canvas* c, float dx, float dy) {
    if (!c || !std::isfinite(dx) || !std::isfinite(dy)) return;
    command(c, [&](Camera& cam) {
        cam.stop();
        cam.panBy(-dx, -dy);
    });
}

void lpr_canvas_zoom_by(lpr_canvas* c, float factor) {
    if (!c || !(factor > 0)) return;
    command(c, [&](Camera& cam) { cam.zoomAround(factor, cam.viewWidth() / 2.0, cam.viewHeight() / 2.0); });
}

void lpr_canvas_fit(lpr_canvas* c) {
    if (c) command(c, [&](Camera& cam) { cam.paged() ? cam.fitPage() : cam.fitWidthKeeping(0.5); });
}

int lpr_canvas_current_page(lpr_canvas* c) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    return c->camera.page();
}

void lpr_canvas_go_to(lpr_canvas* c, int page, float y) {
    if (c) command(c, [&](Camera& cam) { cam.goToPoint(page, y); });
}

int lpr_canvas_reading_point(lpr_canvas* c, float* y) {
    if (y) *y = 0;
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    double at = 0;
    const int page = c->camera.readingPoint(&at);
    if (y) *y = float(at);
    return page;
}

int lpr_canvas_fingerprint(lpr_canvas* c, char out[65]) {
    if (!out) return 0;
    out[0] = 0;
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc || lp_document_fingerprint(c->doc, out) != LP_OK) {
        out[0] = 0;
        return 0;
    }
    return 1;
}

lpr_status lpr_canvas_outline(lpr_canvas* c, lpr_outline** out) {
    if (!c || !out) return LPR_ERR_ARGUMENT;
    *out = nullptr;
    auto* o = new (std::nothrow) lpr_outline;
    if (!o) return LPR_ERR_MEMORY;
    std::lock_guard<std::mutex> lock(c->docMutex);
    o->generation = c->docGeneration;
    lp_outline* src = nullptr;
    if (c->doc && lp_document_outline(c->doc, &src) == LP_OK && src) {
        const int n = lp_outline_count(src);
        o->items.reserve(size_t(std::max(0, n)));
        for (int i = 0; i < n; ++i) {
            lp_outline_item it;
            lp_outline_item_init(&it);
            lp_action a;
            lp_action_init(&a);
            lpr_outline::Item item;
            if (lp_outline_get(src, i, &it) == LP_OK) {
                item.title = it.title ? it.title : "";
                item.depth = it.depth, item.parent = it.parent, item.childCount = it.child_count, item.open = it.open;
            }
            if (lp_outline_action(src, i, &a) == LP_OK && a.kind == LP_ACTION_GOTO) {
                if (a.page < 0 && a.name) lp_document_find_dest(c->doc, a.name, &a);  // a named destination
                if (a.page >= 0 && a.page < int(c->pages.size())) {
                    item.page = a.page;
                    item.y = targetY(c->pages[size_t(a.page)].box, a);
                    char buf[64];
                    const size_t len = lp_document_page_label(c->doc, a.page, buf, sizeof buf);
                    item.label = len > 0 ? std::string(buf) : std::to_string(a.page + 1);
                }
            }
            o->items.push_back(std::move(item));
        }
        lp_outline_close(src);
    }
    *out = o;
    return LPR_OK;
}

void lpr_outline_close(lpr_outline* o) {
    delete o;
}

int lpr_outline_count(const lpr_outline* o) {
    return o ? int(o->items.size()) : 0;
}

void lpr_outline_item_init(lpr_outline_item* item) {
    if (!item) return;
    std::memset(item, 0, sizeof *item);
    item->size = sizeof *item;
    item->title = item->label = "";
    item->parent = item->page = -1;
}

lpr_status lpr_outline_get(const lpr_outline* o, int index, lpr_outline_item* out) {
    if (!o || !out || out->size < sizeof(lpr_outline_item) || index < 0 || index >= int(o->items.size()))
        return LPR_ERR_ARGUMENT;
    const auto& it = o->items[size_t(index)];
    out->title = it.title.c_str();
    out->label = it.label.c_str();
    out->depth = it.depth, out->parent = it.parent, out->child_count = it.childCount, out->open = it.open;
    out->page = it.page;
    out->y = it.y;
    return LPR_OK;
}

int lpr_canvas_outline_current(lpr_canvas* c, const lpr_outline* o) {
    if (!c || !o) return -1;
    std::lock_guard<std::mutex> docLock(c->docMutex);
    if (o->generation != c->docGeneration) return -1;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    const Layout& layout = c->layout;
    if (layout.count() == 0) return -1;
    // How far reading has gone, as a page number plus the part of that page read: the page under a point a
    // quarter of the way down the screen, or, where whole pages are on screen side by side or one at a time,
    // the last of them, read as far as the screen shows.
    const Rect v = c->camera.visible();
    const double big = 1e12;
    int read = 0;
    double part = 0;
    auto shown = [&](int page) {
        const Rect& p = layout.page(page);
        return std::clamp((std::min(v.bottom(), p.bottom()) - p.y) / p.h, 0.0, 1.0) - 1e-6;
    };
    int first = 0, last = -1;
    if (c->camera.paged()) {
        read = layout.spreadLast(layout.spreadOf(std::clamp(c->camera.page(), 0, layout.count() - 1)));
        part = shown(read);
    } else if (!layout.horizontal()) {
        const double point = v.y + 0.25 * v.h;
        layout.pagesIn({-big, -big, 2 * big, point + big}, &first, &last);
        read = std::max(0, last);
        const Rect& p = layout.page(read);
        part = std::clamp((point - p.y) / p.h, 0.0, 1.0);
    } else {
        const bool rtl = layout.rightToLeft();
        const double point = rtl ? v.right() - 0.25 * v.w : v.x + 0.25 * v.w;
        const Rect before = rtl ? Rect{point, -big, 2 * big, 2 * big} : Rect{-big, -big, point + big, 2 * big};
        layout.pagesIn(before, &first, &last);
        read = std::max(0, last);
        part = shown(read);
    }
    const double at = read + std::min(part, 0.9999);
    int best = -1;
    double bestAt = -1;
    for (int i = 0; i < int(o->items.size()); ++i) {
        const auto& it = o->items[size_t(i)];
        if (it.page < 0 || it.page >= layout.count()) continue;
        const double key = it.page + std::clamp(double(it.y), 0.0, 0.9999);
        if (key <= at && key >= bestAt) best = i, bestAt = key;
    }
    return best;
}

void lpr_canvas_stats_init(lpr_canvas_stats* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
}

namespace {

// Called by the camera with inputMutex held (from lpr_canvas_touch): the layout cannot change meanwhile.
bool hitLink(lpr_canvas* c, double sx, double sy) {
    const Camera& cam = c->camera;
    if (c->layout.count() == 0) return false;
    const double x = cam.x() + sx / cam.zoom(), y = cam.y() + sy / cam.zoom();
    int first = 0, last = -1;
    c->layout.pagesIn({x - 1, y - 1, 2, 2}, &first, &last);
    const double slop = kLinkSlopDp * c->options.density / cam.zoom();  // layout units
    std::vector<PageLink> links;
    for (int i = first; i <= last; ++i) {
        const Rect& pr = c->layout.page(i);
        if (x < pr.x - slop || x > pr.right() + slop || y < pr.y - slop || y > pr.bottom() + slop) continue;
        if (!c->pageStore->links(i, &links)) continue;
        // The topmost link (the last drawn) whose area, a little larger for fingers, holds the point.
        for (auto it = links.rbegin(); it != links.rend(); ++it)
            for (const Rect& f : it->areas) {
                const Rect r = onPage(pr, f);
                if (x >= r.x - slop && x <= r.right() + slop && y >= r.y - slop && y <= r.bottom() + slop) {
                    c->tapped = *it;
                    c->tappedComment = false;
                    return true;
                }
            }
    }
    // Then a note, or markup with something to read (free text shows its text already).
    std::vector<Comment> notes;
    for (int i = first; i <= last; ++i) {
        const Rect& pr = c->layout.page(i);
        if (!c->pageStore->comments(i, &notes)) continue;
        for (auto it = notes.rbegin(); it != notes.rend(); ++it) {
            const bool icon = it->type == "Text" || it->type == "FileAttachment" || it->type == "Sound";
            if (!icon && (it->type == "FreeText" || (it->contents.empty() && it->replies.empty()))) continue;
            const Rect r = onPage(pr, it->area);
            if (x >= r.x - slop && x <= r.right() + slop && y >= r.y - slop && y <= r.bottom() + slop) {
                c->tappedNote = *it;
                c->tappedComment = true;
                return true;
            }
        }
    }
    return false;
}

void followLink(lpr_canvas* c) {
    PageLink l;
    bool comment;
    Comment note;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        l = std::move(c->tapped);
        c->tapped = {};
        comment = c->tappedComment;
        c->tappedComment = false;
        if (comment) {
            note = std::move(c->tappedNote);
            c->markedPage = note.page;
            c->markedArea = note.area;
            c->refreshWanted = true;
        }
    }
    if (comment) {
        {
            std::lock_guard<std::mutex> lock(c->linkMutex);
            c->pendingComment = std::move(note);
        }
        if (c->options.wake) c->options.wake(c->options.wake_user);
        if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_COMMENT, 0);
        return;
    }
    if (l.kind == LP_ACTION_GOTO) {
        command(c, [&](Camera& cam) { cam.goToPoint(l.page, l.y); });
    } else if (l.kind == LP_ACTION_NAMED) {
        command(c, [&](Camera& cam) {
            const int n = c->layout.count(), p = cam.page();
            if (n == 0) return;
            if (l.name == "NextPage") cam.goToPage(std::min(n - 1, p + 1));
            if (l.name == "PrevPage") cam.goToPage(std::max(0, p - 1));
            if (l.name == "FirstPage") cam.goToPage(0);
            if (l.name == "LastPage") cam.goToPage(n - 1);
        });
    } else if (l.kind == LP_ACTION_URI) {
        {
            std::lock_guard<std::mutex> lock(c->linkMutex);
            c->pendingUri = l.uri;
        }
        if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_LINK, 0);
    }
}

}  // namespace

namespace {

// Called with inputMutex held. The page under a point of the view, or -1.
int pageAtScreen(lpr_canvas* c, double sx, double sy) {
    const Camera& cam = c->camera;
    if (c->layout.count() == 0) return -1;
    const double x = cam.x() + sx / cam.zoom(), y = cam.y() + sy / cam.zoom();
    int first = 0, last = -1;
    c->layout.pagesIn({x - 1, y - 1, 2, 2}, &first, &last);
    for (int i = first; i <= last; ++i) {
        const Rect& r = c->layout.page(i);
        if (x >= r.x && x <= r.right() && y >= r.y && y <= r.bottom()) return i;
    }
    return -1;
}

// A point of the view in the units of a page (it may lie outside the page).
void screenToPage(lpr_canvas* c, int page, double sx, double sy, double* px, double* py) {
    const Camera& cam = c->camera;
    const Rect& r = c->layout.page(page);
    const double x = cam.x() + sx / cam.zoom(), y = cam.y() + sy / cam.zoom();
    pagePoint(c->pages[size_t(page)].box, (x - r.x) / r.w, (y - r.y) / r.h, px, py);
}

void selectionRects(lpr_canvas* c) {
    Selection& s = c->selection;
    s.rects.clear();
    if (!s.text) return;
    const int count = s.last - s.first + 1;
    const int n = lp_text_selection(s.text, s.first, count, nullptr, 0);
    std::vector<lp_quad> quads(size_t(std::max(0, n)));
    lp_text_selection(s.text, s.first, count, quads.data(), n);
    for (const lp_quad& q : quads) s.rects.push_back(quadFraction(c->pages[size_t(s.page)].box, q));
}

void clearSelection(lpr_canvas* c) {
    Selection& s = c->selection;
    if (s.text) lp_text_close(s.text);
    s = Selection{};
}

// The handles' knobs on screen: below the start of the first line and the end of the last.
bool handlePoints(const lpr_canvas* c, const Camera& cam, const Selection& s, double knob, double* sx, double* sy,
                  double* ex, double* ey) {
    if (!s.active || s.rects.empty() || s.page < 0 || s.page >= c->layout.count()) return false;
    const Rect& pr = c->layout.page(s.page);
    const Rect a = onPage(pr, s.rects.front()), b = onPage(pr, s.rects.back());
    *sx = (a.x - cam.x()) * cam.zoom();
    *sy = (a.bottom() - cam.y()) * cam.zoom() + knob;
    *ex = (b.right() - cam.x()) * cam.zoom();
    *ey = (b.bottom() - cam.y()) * cam.zoom() + knob;
    return true;
}

// Selection gestures, before the camera sees the touch (inputMutex held). True when the touch was used here.
bool selectionTouch(lpr_canvas* c, const std::vector<Pointer>& p, double t, bool cancelled, bool* changed) {
    Selection& s = c->selection;
    const bool down = s.lastCount == 0 && p.size() == 1;
    s.lastCount = p.size();
    const double slop = c->camera.tapSlop;
    if (s.drag != Selection::Drag::None) {
        if (p.size() != 1 || cancelled) {
            s.drag = Selection::Drag::None;  // lifted (or a second finger): the selection stays
            *changed = true;
            return true;
        }
        // The finger holds a handle by its knob, below the line: the end is looked for where the line was.
        double px, py;
        screenToPage(c, s.page, p[0].x - s.grabDx, p[0].y - s.grabDy, &px, &py);
        const int hit = lp_text_hit(s.text, px, py, 1e9);  // the nearest character, wherever the finger is
        if (hit < 0) return true;
        const int first = s.first, last = s.last;
        switch (s.drag) {
            case Selection::Drag::Extend:
                s.first = std::min(s.wordFirst, hit);
                s.last = std::max(s.wordLast, hit);
                break;
            case Selection::Drag::Start: s.first = std::min(hit, s.last); break;
            case Selection::Drag::End: s.last = std::max(hit, s.first); break;
            case Selection::Drag::None: break;
        }
        if (s.first != first || s.last != last) {
            selectionRects(c);
            *changed = true;
        }
        return true;
    }
    if (!s.active) return false;
    if (down) {
        // A finger on a handle drags that end.
        const double knob = kKnobDp * c->options.density, reach = kHandleReachDp * c->options.density;
        double sx, sy, ex, ey;
        if (handlePoints(c, c->camera, s, knob, &sx, &sy, &ex, &ey)) {
            const double ds = std::hypot(p[0].x - sx, p[0].y - sy), de = std::hypot(p[0].x - ex, p[0].y - ey);
            if (std::min(ds, de) <= reach) {
                s.drag = ds <= de ? Selection::Drag::Start : Selection::Drag::End;
                // The middle of the line at that end, from the knob's place.
                const Camera& cam = c->camera;
                const Rect& pr = c->layout.page(s.page);
                const Rect line = onPage(pr, s.drag == Selection::Drag::Start ? s.rects.front() : s.rects.back());
                const double lx = s.drag == Selection::Drag::Start ? sx : ex;
                const double ly = (line.y + line.h / 2 - cam.y()) * cam.zoom();
                s.grabDx = p[0].x - lx;
                s.grabDy = p[0].y - ly;
                *changed = true;
                return true;
            }
        }
        s.tapX = p[0].x, s.tapY = p[0].y, s.tapT = t, s.tapMoved = false;
        return false;
    }
    if (!p.empty()) {
        if (std::hypot(p[0].x - s.tapX, p[0].y - s.tapY) > slop || p.size() > 1) s.tapMoved = true;
        return false;
    }
    // Lifted: a tap clears the selection and does nothing else (no page turn, no link, no menu).
    if (!cancelled && !s.tapMoved && t - s.tapT <= 0.5) {
        clearSelection(c);
        c->camera.touch({}, t, true);
        *changed = true;
        return true;
    }
    return false;
}

}  // namespace

lpr_status lpr_canvas_create(lpr_core* core, const lpr_canvas_options* options, lpr_canvas** out) {
    if (!core || !out || (options && options->size < sizeof(lpr_canvas_options))) return LPR_ERR_ARGUMENT;
    *out = nullptr;
    auto* c = new (std::nothrow) lpr_canvas;
    if (!c) return LPR_ERR_MEMORY;
    c->core = core;
    lpr_canvas_options_init(&c->options);
    if (options) c->options = *options;
    if (c->options.threads <= 0) c->options.threads = std::max(1, int(std::thread::hardware_concurrency()) - 2);
    if (c->options.tile_size <= 0) c->options.tile_size = 512;
    if (c->options.cache_bytes <= 0) c->options.cache_bytes = int64_t(192) << 20;
    if (!(c->options.density > 0)) c->options.density = 1;
    lpr_canvas_display_init(&c->display);
    c->pageStore = std::make_unique<PageStore>();
    if (c->options.fling_time_constant > 0) c->camera.flingTau = c->options.fling_time_constant;
    c->search = std::make_unique<Search>([c] {
        // New highlights: the screen is out of date (on e-paper too).
        {
            std::lock_guard<std::mutex> lock(c->inputMutex);
            c->refreshWanted = true;
        }
        if (c->options.wake) c->options.wake(c->options.wake_user);
    });
    c->comments = std::make_unique<Comments>([c] {
        if (c->options.wake) c->options.wake(c->options.wake_user);
    });
    c->camera.tapLink = [c](double sx, double sy) { return hitLink(c, sx, sy); };
    // Touch slop and fling thresholds scale with the screen density.
    c->camera.flingMinSpeed *= c->options.density;
    c->camera.flingStopSpeed *= c->options.density;
    c->camera.tapSlop *= c->options.density;
    c->camera.doubleTapSlop *= c->options.density;
    *out = c;
    return LPR_OK;
}

void lpr_canvas_destroy(lpr_canvas* c) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        closeDocument(c);
    }
    c->pageStore.reset();
    delete c;
}

lpr_status lpr_canvas_open_fd(lpr_canvas* c, int fd, const char* password) {
    if (!c) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    const lp_status s = lp_document_open_fd(lpr_core_engine(c->core), fd, password, &doc);
    if (s != LP_OK) return lpr_status_from_engine(s);
    return adopt(c, doc);
}

lpr_status lpr_canvas_open_file(lpr_canvas* c, const char* path, const char* password) {
    if (!c || !path) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    const lp_status s = lp_document_open_file(lpr_core_engine(c->core), path, password, &doc);
    if (s != LP_OK) return lpr_status_from_engine(s);
    return adopt(c, doc);
}

int lpr_canvas_page_count(const lpr_canvas* c) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    return int(c->pages.size());
}

lpr_status lpr_canvas_gpu_attach(lpr_canvas* c) {
    if (!c) return LPR_ERR_ARGUMENT;
    auto backend = createGlesBackend();
    if (!backend) return LPR_ERR_INTERNAL;
    attachBackend(c, std::move(backend));
    return LPR_OK;
}

lpr_status lpr_canvas_gpu_attach_metal(lpr_canvas* c, void* metalLayer) {
    if (!c || !metalLayer) return LPR_ERR_ARGUMENT;
    auto backend = createMetalBackend(metalLayer);
    if (!backend) return LPR_ERR_INTERNAL;
    attachBackend(c, std::move(backend));
    return LPR_OK;
}

void lpr_canvas_gpu_detach(lpr_canvas* c, int contextLost) {
    if (!c || !c->backend) return;
    if (contextLost) {
        c->backend->contextLost();
        c->gpu.clear();
        c->stale.clear();
        c->edited.clear();
        c->gpuBytes = 0;
    } else {
        destroyTextures(c);
    }
    c->viewRecreate = true;  // the view's tiles were the GPU's: they must come again
    c->backend.reset();
}

void lpr_canvas_resize(lpr_canvas* c, int w, int h) {
    if (!c) return;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    c->camera.resize(w, h);
}

void lpr_canvas_touch(lpr_canvas* c, int count, const int32_t* ids, const float* xy, int64_t timeNs, int cancelled) {
    if (!c || count < 0 || (count > 0 && (!ids || !xy))) return;
    std::vector<Pointer> p;
    p.reserve(size_t(count));
    for (int i = 0; i < count; ++i) p.push_back({ids[i], xy[2 * i], xy[2 * i + 1]});
    Camera::Action action = Camera::Action::None;
    int before, after;
    bool selectionChanged = false, selected = false;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        before = c->camera.page();
        if (!selectionTouch(c, p, seconds(timeNs), cancelled != 0, &selectionChanged))
            action = c->camera.touch(p, seconds(timeNs), cancelled != 0);
        after = c->camera.page();
        selected = c->selection.active;
        if (selectionChanged) c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (action == Camera::Action::Link) followLink(c);
    if (!c->options.event) return;
    if (selectionChanged) c->options.event(c->options.event_user, LPR_EVENT_SELECTION, selected ? 1 : 0);
    if (after != before) c->options.event(c->options.event_user, LPR_EVENT_PAGE, after);
    if (action == Camera::Action::Menu) c->options.event(c->options.event_user, LPR_EVENT_MENU, 0);
}

unsigned lpr_canvas_draw(lpr_canvas* c, int64_t frameTimeNs) {
    if (!c) return 0;
    const auto start = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> docLock(c->docMutex);
    if (c->drawnGeneration != c->docGeneration) {
        c->drawnGeneration = c->docGeneration;
        destroyTextures(c);
        c->statsCount = c->intervalCount = c->janky = 0;
        c->lastFrameNs = 0;
        c->frame = 0;
        c->presentedAny = c->presentedFast = c->presentedComplete = c->timedOut = false;
        c->settleStartNs = c->flashUntilNs = 0;
        c->qualitySinceFull = c->presents = c->fullRefreshes = 0;
    }
    if (c->viewRecreate.exchange(false) && c->doc) {
        destroyTextures(c);
        createView(c);
    }
    ++c->frame;
    Camera cam;
    lpr_canvas_display display;
    int selPage = -1;
    std::vector<Rect> selRects;
    int markedPage = -1;
    Rect markedArea;
    bool animating, touching, refresh, full;
    InkRecord live;  // the stroke being drawn, if any
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        animating = c->camera.advance(seconds(frameTimeNs));
        touching = c->camera.touching();
        cam = c->camera;
        display = c->display;
        markedPage = c->markedPage;
        markedArea = c->markedArea;
        if (c->selection.active) {
            selPage = c->selection.page;
            selRects = c->selection.rects;
        }
        refresh = c->refreshWanted;
        full = c->fullWanted;
        if (c->live.active && !c->live.erasing) live = c->live.stroke;
    }
    const bool epaper = display.epaper != 0;
    const bool still = !animating && !touching;

    // The view follows the layout and the way pages are drawn.
    const uint32_t paper = display.paper ? display.paper & 0xFFFFFFu : 0xFFFFFFu;
    if ((display.night != 0) != c->renderNight || paper != c->renderPaper ||
        (display.color_panel != 0) != c->renderPanel) {
        c->renderNight = display.night != 0;
        c->renderPaper = paper;
        c->renderPanel = display.color_panel != 0;
        c->viewRenderDirty = true;
    }
    if (c->view && c->viewLayoutDirty) {
        std::vector<double> rects;
        rects.reserve(size_t(c->layout.count()) * 4);
        for (int i = 0; i < c->layout.count(); ++i) {
            const Rect& r = c->layout.page(i);
            rects.insert(rects.end(), {r.x, r.y, r.w, r.h});
        }
        lp_view_set_layout(c->view, rects.data(), c->layout.count());
        c->viewLayoutDirty = false;
        // Tiles the compositor keeps by their place (kept through a change of look or an edit, and those still to
        // be kept so) move with their pages.
        auto replace = [&](GpuTile& t) {
            if (t.page < 0 || t.page >= c->layout.count() || size_t(t.page) >= c->placedPages.size()) return;
            const Rect& was = c->placedPages[size_t(t.page)];
            const Rect& now = c->layout.page(t.page);
            if (was.w <= 0 || was.h <= 0) return;
            const double sx = now.w / was.w, sy = now.h / was.h;
            t.area =
                Rect{now.x + (t.area.x - was.x) * sx, now.y + (t.area.y - was.y) * sy, t.area.w * sx, t.area.h * sy};
        };
        for (GpuTile& t : c->stale) replace(t);
        for (GpuTile& t : c->edited) replace(t);
        for (auto& [id, t] : c->gpu) replace(t);
        if (!c->placedPages.empty()) {
            c->pastPlaces.push_front(c->placedPages);
            if (c->pastPlaces.size() > 4) c->pastPlaces.pop_back();
        }
        c->placedPages.resize(size_t(c->layout.count()));
        for (int i = 0; i < c->layout.count(); ++i) c->placedPages[size_t(i)] = c->layout.page(i);
    }
    if (c->view && c->viewRenderDirty) {
        lp_render_params rp;
        lp_render_params_init(&rp);
        rp.background = 0xFFFFFFFFu;
        rp.layers = c->layersChanged ? c->layers : nullptr;
        rp.look =
            (c->renderNight ? uint32_t(LP_LOOK_NIGHT) : 0u) | (c->renderPanel ? uint32_t(LP_LOOK_COLOR_PANEL) : 0u);
        // Tiles come at steps of scale and are resampled to the screen, which would smear a dither into
        // in-between colours: every level kept, the panel quantizes on its own.
        if (c->renderPanel) rp.levels = 256;
        rp.paper = c->renderPaper;
        lp_view_set_render(c->view, &rp);
        c->viewRenderDirty = false;
        // Every tile goes: the ones on the GPU are shown under the new ones until those are complete (the
        // first set kept, should the state change again before then).
        if (c->stale.empty()) {
            for (auto& [id, t] : c->gpu) c->stale.push_back(t);
        } else if (c->backend) {
            for (auto& [id, t] : c->gpu) c->backend->destroyTexture(t.texture);
        }
        for (auto& [id, t] : c->gpu) c->gpuBytes -= t.bytes;
        c->gpu.clear();
    }

    // Pages edited since the last frame: their tiles stay over the new ones until those cover the screen.
    for (int page : c->editedPages) keepEditedTiles(c, page);
    c->editedPages.clear();

    const Rect view = cam.visible();
    const double z = cam.zoom();
    c->zoom = z;
    int first = 0, last = -1;
    if (cam.paged() && c->layout.count() > 0) {
        // Only the spread read, even where the screen shows past its edges.
        first = cam.page();
        last = c->layout.spreadLast(c->layout.spreadOf(first));
    } else {
        c->layout.pagesIn(view, &first, &last);
    }
    c->firstVisible = cam.page();
    {
        std::vector<int> shown;
        for (int i = first; i <= last; ++i) shown.push_back(i);
        c->pageStore->want(shown);  // links, comments and text of the pages on screen
        std::lock_guard<std::mutex> lock(c->shownMutex);
        c->shownPages = std::unordered_set<int>(shown.begin(), shown.end());
    }

    // Tell the view what the screen shows and where it is going.
    if (c->view) {
        lp_viewport vp;
        lp_viewport_init(&vp);
        // The whole screen, also paged where it shows the edges of the neighbours: the view sizes the target
        // area from it.
        vp.x = view.x, vp.y = view.y, vp.width = view.w, vp.height = view.h;
        vp.scale = z;
        vp.vx = cam.velocityX();
        vp.vy = cam.velocityY();
        if (!still) vp.flags |= LP_VIEWPORT_MOVING;
        const double onwards = c->layout.rightToLeft() ? -1 : 1;
        if (cam.paged() && c->layout.count() > 0 && still) {
            // At rest the next spread is the likely next screen: sharp at the fit it opens at, so that a turn
            // shows final content at once.
            const int ns = c->layout.spreadOf(first) + 1;
            if (ns < c->layout.spreadCount()) {
                const Rect& sr = c->layout.spread(ns);
                const bool atFit = z <= cam.fitPageZoom() * 1.001;
                vp.target_x = sr.x + sr.w / 2;
                vp.target_y = sr.y + sr.h / 2;
                vp.target_scale = atFit ? std::min(cam.viewWidth() / sr.w, cam.viewHeight() / sr.h) : z;
                if (!atFit) {  // zoomed: the screen a turn lands on, the start of the next spread
                    vp.target_x = (onwards > 0 ? sr.x : sr.right()) + onwards * view.w / 2;
                    vp.target_y = sr.y + view.h / 2;
                }
            }
        } else if (still && c->layout.horizontal()) {
            vp.vx = onwards * 1e-3;  // ahead means across, not down
        }
        lp_view_update(c->view, &vp);
    }
    for (auto& r : c->inkShown) r->told = true;  // the view knows of these edits now
    takeEvicted(c);
    bool more = false;
    size_t uploaded = uploadTiles(c, kUploadBudgetMs, &more);

    std::vector<lp_view_draw> list;
    uint32_t state = 0;
    auto readList = [&] {
        state = 0;
        list.clear();
        if (!c->view) return;
        const int n = lp_view_draw_list(c->view, nullptr, 0, &state);
        list.resize(size_t(std::max(0, n)));
        if (n > 0) list.resize(size_t(lp_view_draw_list(c->view, list.data(), n, &state)));
    };
    readList();
    bool complete = !c->view || (state & LP_VIEW_COMPLETE) != 0;
    if (epaper && still && !complete) {
        // E-paper at rest, page not final yet: nothing moves, so upload more, but only until the screen is
        // complete and within a bounded time.
        const auto waitStart = std::chrono::steady_clock::now();
        while (!complete && msSince(waitStart) < kWaitUploadBudgetMs) {
            const size_t n = uploadTiles(c, 4, &more);
            if (n == 0) break;
            uploaded += n;
            readList();
            complete = (state & LP_VIEW_COMPLETE) != 0;
        }
    }
    if (complete) {
        // The pages are drawn with every edit the view was told of.
        if (c->backend)
            for (GpuTile& t : c->edited) c->backend->destroyTexture(t.texture);
        c->edited.clear();
        c->inkShown.erase(std::remove_if(c->inkShown.begin(), c->inkShown.end(), [](auto& r) { return r->told; }),
                          c->inkShown.end());
    }
    if (complete && !c->stale.empty()) {
        if (c->backend)
            for (GpuTile& t : c->stale) c->backend->destroyTexture(t.texture);
        c->stale.clear();
    }
    lp_view_stats vs;
    lp_view_stats_init(&vs);
    if (c->view) lp_view_get_stats(c->view, &vs);
    c->level = vs.level;

    auto toScreen = [&](const Rect& r, int* x, int* y, int* w, int* h) {
        const double x0 = std::round((r.x - view.x) * z), y0 = std::round((r.y - view.y) * z);
        const double x1 = std::round((r.right() - view.x) * z), y1 = std::round((r.bottom() - view.y) * z);
        *x = int(x0), *y = int(y0), *w = int(x1 - x0), *h = int(y1 - y0);
    };

    // Should this frame reach the screen, and how?
    const ViewKey key{view.x, view.y, z, cam.viewWidth(), cam.viewHeight(), cam.page(), cam.paged()};
    const bool changed = !c->presentedAny || !(key == c->presented);
    bool present = true, again = false;
    lpr_update update = LPR_UPDATE_NORMAL;
    bool flash = false;
    if (epaper && c->pages.empty()) {
        present = false;  // no document yet: keep the screen as it is (no flash for nothing)
    } else if (epaper && c->flashUntilNs) {
        // The black frame of a flash is on screen: the page follows once the panel has shown it.
        present = false;
        if (frameTimeNs >= c->flashUntilNs || !still) {
            c->flashUntilNs = 0;
            present = true;
            update = LPR_UPDATE_QUALITY;
        } else {
            again = true;
        }
    } else if (epaper) {
        present = false;
        const bool drawing = !live.points.empty();
        if (!still || drawing) {
            // Fingers move, or the stylus draws: a light preview with whatever is ready, a few times a second.
            c->settleStartNs = 0;
            if (changed || uploaded > 0 || drawing) {
                const int64_t interval = display.preview_interval_ms > 0
                                             ? int64_t(display.preview_interval_ms) * 1'000'000
                                             : kPreviewIntervalNs;
                if (frameTimeNs - c->lastPresentNs >= interval) {
                    present = true;
                    update = LPR_UPDATE_FAST;
                } else {
                    again = true;
                }
            }
        } else if (changed || refresh || c->presentedFast || !c->presentedComplete) {
            // At rest: the final frame once every visible tile is sharp, or what is ready after a timeout.
            // After a timeout the screen waits for the missing tiles alone (no new timeout, no flashing).
            if (!c->settleStartNs) c->settleStartNs = frameTimeNs;
            const bool late = frameTimeNs - c->settleStartNs >= kSettleTimeoutNs;
            const bool onlyMissing = !changed && !refresh && !c->presentedFast && c->timedOut;
            if (complete || (late && !onlyMissing)) {
                present = true;
                c->timedOut = !complete;
                const int every = display.full_refresh_every;
                if (full || (every > 0 && c->qualitySinceFull + 1 >= every)) {
                    update = LPR_UPDATE_FULL;
                    c->qualitySinceFull = 0;
                    ++c->fullRefreshes;
                    if (display.full_refresh_flash) {
                        flash = true;
                        c->flashUntilNs = frameTimeNs + kFlashNs;
                        again = true;
                    }
                } else {
                    update = LPR_UPDATE_QUALITY;
                    ++c->qualitySinceFull;
                }
                c->settleMsLast = float(double(frameTimeNs - c->settleStartNs) / 1e6);
                c->settleStartNs = 0;
            } else if (!onlyMissing) {
                again = true;  // poll for the timeout; finished tiles also wake the shell
            }
        }
    }
    if (present) {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        c->refreshWanted = false;
        if (update == LPR_UPDATE_FULL || !epaper) c->fullWanted = false;
    }

    double waitMs = 0;
    if (flash) {
        // One black frame; the page comes in a later frame. The screen is not up to date yet.
        if (c->backend) {
            const auto beginStart = std::chrono::steady_clock::now();
            c->backend->begin(cam.viewWidth(), cam.viewHeight(), kFlash);
            waitMs = msSince(beginStart);
            c->backend->end();
        }
        c->presentedAny = false;
        c->lastPresentNs = frameTimeNs;
        ++c->presents;
        publishStats(c, float(std::max(0.0, msSince(start) - waitMs)));
        return LPR_DRAW_AGAIN | LPR_DRAW_PRESENT | (unsigned(LPR_UPDATE_FULL) << 2);
    }
    if (present && c->backend) {
        // The first GL call of a frame may wait for a free buffer (vsync back-pressure): not counted as work.
        const auto beginStart = std::chrono::steady_clock::now();
        const uint32_t around = display.background ? display.background | 0xFF000000u : kBackground;
        c->backend->begin(cam.viewWidth(), cam.viewHeight(), epaper ? kEpaperBackground : around);
        waitMs = msSince(beginStart);
        c->backend->setTone(1.f + kDarknessGamma * display.text_darkness, display.saturation);
    }
    std::vector<std::pair<Rect, bool>> highlights;
    if (present && c->backend) {
        int x, y, w, h;
        // Under the tiles, the colour the page's white is drawn in.
        const uint32_t sheet = c->renderNight ? kNightPaper : 0xFF000000u | c->renderPaper;
        for (int i = first; i <= last; ++i) {
            toScreen(c->layout.page(i), &x, &y, &w, &h);
            c->backend->fillRect(x, y, w, h, sheet);
        }
        // Tiles from before a change of how pages are drawn, then what the view lists, bottom to top.
        auto shown = [&](const GpuTile& t) { return t.page >= first && t.page <= last && t.area.intersects(view); };
        for (const GpuTile& t : c->stale) {
            if (!shown(t)) continue;
            toScreen(t.area, &x, &y, &w, &h);
            c->backend->drawTexture(t.texture, x, y, w, h);
        }
        for (const lp_view_draw& d : list) {
            auto it = c->gpu.find(d.id);
            if (it == c->gpu.end() || !shown(it->second)) continue;
            toScreen(Rect{d.x + it->second.dx, d.y + it->second.dy, d.width, d.height}, &x, &y, &w, &h);
            c->backend->drawTexture(it->second.texture, x, y, w, h);
        }
        // Edited pages as they were, over their new tiles until those are complete; then the strokes the pages
        // are not drawn with yet, and the one being drawn.
        for (const GpuTile& t : c->edited) {
            if (!shown(t)) continue;
            toScreen(t.area, &x, &y, &w, &h);
            c->backend->drawTexture(t.texture, x, y, w, h);
        }
        for (const auto& r : c->inkShown) drawInk(c, *r, view, z, c->renderNight, c->renderPaper);
        if (!live.points.empty()) drawInk(c, live, view, z, c->renderNight, c->renderPaper);
    }
    for (int i = first; i <= last && present && c->backend; ++i) {
        const Rect& pr = c->layout.page(i);
        int x, y, w, h;
        c->search->onPage(i, &highlights);
        for (const auto& [f, current] : highlights) {
            toScreen(onPage(pr, f), &x, &y, &w, &h);
            c->backend->blendRect(x, y, std::max(1, w), std::max(1, h), current ? kCurrentHit : kHit);
        }
        if (i == markedPage) {
            toScreen(onPage(pr, markedArea), &x, &y, &w, &h);
            const int e = std::max(1, int(std::lround(2 * c->options.density)));
            w = std::max(w, 1), h = std::max(h, 1);
            c->backend->blendRect(x, y, w, h, kMarked);
            c->backend->fillRect(x - e, y - e, w + 2 * e, e, kMarkedEdge);
            c->backend->fillRect(x - e, y + h, w + 2 * e, e, kMarkedEdge);
            c->backend->fillRect(x - e, y, e, h, kMarkedEdge);
            c->backend->fillRect(x + w, y, e, h, kMarkedEdge);
        }
        if (i == selPage)
            for (const Rect& f : selRects) {
                toScreen(onPage(pr, f), &x, &y, &w, &h);
                c->backend->blendRect(x, y, std::max(1, w), std::max(1, h), kSelection);
            }
    }
    if (present && c->backend && selPage >= first && selPage <= last && !selRects.empty()) {
        // Handles: a bar along each end of the selection and a knob below it.
        const double d = c->options.density;
        const int bar = std::max(1, int(std::lround(2 * d))), knob = int(std::lround(2 * kKnobDp * d));
        const Rect& pr = c->layout.page(selPage);
        int x, y, w, h;
        toScreen(onPage(pr, selRects.front()), &x, &y, &w, &h);
        c->backend->fillRect(x - bar / 2, y, bar, h, kHandle);
        c->backend->fillRect(x - knob / 2, y + h, knob, knob, kHandle);
        toScreen(onPage(pr, selRects.back()), &x, &y, &w, &h);
        c->backend->fillRect(x + w - bar / 2, y, bar, h, kHandle);
        c->backend->fillRect(x + w - knob / 2, y + h, knob, knob, kHandle);
    }
    if (present && c->backend) c->backend->end();
    if (present) {
        c->presented = key;
        c->presentedAny = true;
        c->presentedFast = update == LPR_UPDATE_FAST;
        c->presentedComplete = complete;
        c->lastPresentNs = frameTimeNs;
        ++c->presents;
    }

    if (present) noteInterval(c, frameTimeNs, animating || (epaper && !still));
    publishStats(c, present ? float(std::max(0.0, msSince(start) - waitMs)) : -1.f);
    if (!epaper) again = animating;
    unsigned r = (again || more) ? LPR_DRAW_AGAIN : 0u;
    if (present) r |= LPR_DRAW_PRESENT | (unsigned(update) << 2);
    return r;
}

lpr_update lpr_canvas_draw_update(unsigned r) {
    return static_cast<lpr_update>((r >> 2) & 3u);
}

void lpr_canvas_get_stats(lpr_canvas* c, lpr_canvas_stats* out) {
    if (!c || !out || out->size < sizeof(lpr_canvas_stats)) return;
    std::lock_guard<std::mutex> lock(c->statsMutex);
    *out = c->published;
}

}  // extern "C"

namespace lpr::canvas {

void attachBackend(lpr_canvas* c, std::unique_ptr<Backend> backend) {
    c->backend = std::move(backend);
    c->gpu.clear();
    c->stale.clear();
    c->gpuBytes = 0;
    c->viewRecreate = true;
}

void waitIdle(lpr_canvas* c) {
    // Also idle when the remaining work is held back (by the memory budget): only a draw can let it go on.
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(c->docMutex);
            lp_view_stats vs;
            lp_view_stats_init(&vs);
            if (c->view) lp_view_get_stats(c->view, &vs);
            if (vs.queued - vs.held_back <= 0 && vs.rendering == 0 && c->pageStore->idle()) return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

}  // namespace lpr::canvas

size_t lpr_canvas_take_link(lpr_canvas* c, char* buf, size_t cap) {
    if (!c) return 0;
    std::string uri;
    {
        std::lock_guard<std::mutex> lock(c->linkMutex);
        if (!buf || cap == 0) return c->pendingUri.size();  // only measuring: kept
        uri.swap(c->pendingUri);
    }
    if (buf && cap > 0) {
        size_t n = std::min(uri.size(), cap - 1);
        while (n > 0 && n < uri.size() && (static_cast<unsigned char>(uri[n]) & 0xC0) == 0x80) --n;  // whole UTF-8
        std::memcpy(buf, uri.data(), n);
        buf[n] = '\0';
    }
    return uri.size();
}

void lpr_search_options_init(lpr_search_options* o) {
    if (!o) return;
    std::memset(o, 0, sizeof *o);
    o->size = sizeof *o;
}

void lpr_search_state_init(lpr_search_state* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
    s->current = -1;
}

void lpr_search_match_init(lpr_search_match* m) {
    if (!m) return;
    std::memset(m, 0, sizeof *m);
    m->size = sizeof *m;
}

lpr_status lpr_canvas_search(lpr_canvas* c, const char* query, const lpr_search_options* options) {
    if (!c || !query || (options && options->size < sizeof(lpr_search_options))) return LPR_ERR_ARGUMENT;
    lp_search_options so;
    lp_search_options_init(&so);
    if (options) {
        so.match_case = options->match_case;
        so.match_diacritics = options->match_diacritics;
        so.whole_word = options->whole_word;
    }
    std::lock_guard<std::mutex> lock(c->docMutex);  // the document stays open while the worker starts
    if (!c->doc) return LPR_ERR_ARGUMENT;
    if (!*query) {
        c->search->stop();
    } else {
        std::vector<lp_page_box> boxes;
        boxes.reserve(c->pages.size());
        for (const PageSpec& p : c->pages) boxes.push_back(p.box);
        int from;
        {
            std::lock_guard<std::mutex> input(c->inputMutex);
            from = c->camera.page();
        }
        c->search->start(c->doc, std::move(boxes), query, so, from);
    }
    {
        std::lock_guard<std::mutex> input(c->inputMutex);
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    return LPR_OK;
}

void lpr_canvas_search_clear(lpr_canvas* c) {
    if (!c) return;
    c->search->stop();
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_search_state(lpr_canvas* c, lpr_search_state* out) {
    if (!c || !out || out->size < sizeof(lpr_search_state)) return;
    out->active = c->search->active() ? 1 : 0;
    out->done = c->search->done() ? 1 : 0;
    out->count = c->search->count();
    out->pages_searched = c->search->pagesSearched();
    out->current = c->search->current();
}

lpr_status lpr_canvas_search_get(lpr_canvas* c, int index, lpr_search_match* out) {
    if (!c || !out || out->size < sizeof(lpr_search_match)) return LPR_ERR_ARGUMENT;
    SearchMatch m;
    if (!c->search->get(index, &m)) return LPR_ERR_ARGUMENT;
    out->page = m.page;
    size_t n = std::min(m.snippet.size(), sizeof out->snippet - 1);
    while (n > 0 && n < m.snippet.size() && (static_cast<unsigned char>(m.snippet[n]) & 0xC0) == 0x80) --n;
    std::memcpy(out->snippet, m.snippet.data(), n);
    out->snippet[n] = '\0';
    out->match_offset = std::min(m.offset, int(n));
    out->match_length = std::max(0, std::min(m.length, int(n) - out->match_offset));
    return LPR_OK;
}

void lpr_canvas_search_show(lpr_canvas* c, int index) {
    if (!c) return;
    SearchMatch m;
    if (!c->search->get(index, &m)) return;
    c->search->setCurrent(index);
    const double top = m.rects.empty() ? 0 : m.rects.front().y;
    command(c, [&](Camera& cam) {
        if (m.page < 0 || m.page >= c->layout.count()) return;
        // Continuous: the match a third of the way down the screen, not at its very top.
        const double screen = cam.viewHeight() / cam.zoom() / std::max(1.0, c->layout.page(m.page).h);
        cam.goToPoint(m.page, float(std::max(0.0, top - screen / 3)));
        c->refreshWanted = true;
    });
}

int lpr_canvas_search_step(lpr_canvas* c, int direction) {
    if (!c) return -1;
    const int n = c->search->count();
    if (n == 0) return -1;
    int i = c->search->current();
    if (i < 0) {
        i = c->search->firstFrom(lpr_canvas_current_page(c));
        if (direction < 0) i = (i + n - 1) % n;
    } else {
        i = direction < 0 ? (i + n - 1) % n : (i + 1) % n;
    }
    lpr_canvas_search_show(c, i);
    return i;
}

int lpr_canvas_select_at(lpr_canvas* c, float x, float y) {
    if (!c || !std::isfinite(x) || !std::isfinite(y)) return 0;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        const int page = pageAtScreen(c, x, y);
        if (page < 0) return 0;
        lp_text* text = c->pageStore->pageText(page);
        if (!text) return 0;
        double px, py;
        screenToPage(c, page, x, y, &px, &py);
        const int hit = lp_text_hit(text, px, py, kSelectTolerance);
        if (hit < 0) {
            lp_text_close(text);
            return 0;
        }
        int first = hit;
        int len = lp_text_word(text, hit, &first);
        if (len <= 0) first = hit, len = 1;
        const bool fingerDown = c->camera.touching();
        clearSelection(c);
        Selection& s = c->selection;
        s.active = true;
        s.page = page;
        s.text = text;
        s.first = s.wordFirst = first;
        s.last = s.wordLast = first + len - 1;
        // With the finger still down it extends the selection; selected without one, the next touch is new.
        s.drag = fingerDown ? Selection::Drag::Extend : Selection::Drag::None;
        s.grabDx = s.grabDy = 0;
        s.lastCount = fingerDown ? 1 : 0;
        selectionRects(c);
        c->camera.touch({}, 0, true);  // the finger now extends the selection: no pan, no fling
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_SELECTION, 1);
    return 1;
}

void lpr_canvas_select_clear(lpr_canvas* c) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        if (!c->selection.active) return;
        clearSelection(c);
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_SELECTION, 0);
}

void lpr_selection_init(lpr_selection* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
    s->page = -1;
}

void lpr_canvas_selection(lpr_canvas* c, lpr_selection* out) {
    if (!c || !out || out->size < sizeof(lpr_selection)) return;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    const Selection& s = c->selection;
    const Camera& cam = c->camera;
    out->active = s.active ? 1 : 0;
    out->page = s.active ? s.page : -1;
    out->dragging = s.drag != Selection::Drag::None ? 1 : 0;
    out->x0 = out->y0 = out->x1 = out->y1 = 0;
    if (!s.active || s.rects.empty()) return;
    const Rect& pr = c->layout.page(s.page);
    double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    for (const Rect& f : s.rects) {
        const Rect r = onPage(pr, f);
        x0 = std::min(x0, r.x), y0 = std::min(y0, r.y), x1 = std::max(x1, r.right()), y1 = std::max(y1, r.bottom());
    }
    out->x0 = float((x0 - cam.x()) * cam.zoom());
    out->y0 = float((y0 - cam.y()) * cam.zoom());
    out->x1 = float((x1 - cam.x()) * cam.zoom());
    out->y1 = float((y1 - cam.y()) * cam.zoom());
}

size_t lpr_canvas_selection_text(lpr_canvas* c, char* buf, size_t cap) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->inputMutex);
    const Selection& s = c->selection;
    if (!s.active || !s.text) {
        if (buf && cap > 0) buf[0] = '\0';
        return 0;
    }
    return lp_text_plain(s.text, s.first, s.last - s.first + 1, buf, cap);
}

namespace {

// Copies a UTF-8 string, cut to cap at a character, NUL-terminated.
void copyUtf8(const char* src, char* dst, size_t cap) {
    if (cap == 0) return;
    size_t n = std::min(std::strlen(src), cap - 1);
    while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
    std::memcpy(dst, src, n);
    dst[n] = '\0';
}

}  // namespace

void lpr_document_prefs_init(lpr_document_prefs* p) {
    if (!p) return;
    std::memset(p, 0, sizeof *p);
    p->size = sizeof *p;
    p->spreads = -1;
}

int lpr_canvas_document_prefs(lpr_canvas* c, lpr_document_prefs* out) {
    if (!out || out->size < sizeof(lpr_document_prefs)) return 0;
    lpr_document_prefs_init(out);
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc) return 0;
    lp_viewer_prefs v;
    lp_viewer_prefs_init(&v);
    if (lp_document_viewer_prefs(c->doc, &v) == LP_OK) {
        out->right_to_left = v.right_to_left != 0;
        out->show_title = v.display_title != 0;
        switch (v.page_layout) {
            case LP_PAGE_LAYOUT_SINGLE_PAGE:
            case LP_PAGE_LAYOUT_ONE_COLUMN: out->spreads = 0; break;
            case LP_PAGE_LAYOUT_TWO_COLUMN_LEFT:
            case LP_PAGE_LAYOUT_TWO_PAGE_LEFT: out->spreads = 1; break;
            case LP_PAGE_LAYOUT_TWO_COLUMN_RIGHT:
            case LP_PAGE_LAYOUT_TWO_PAGE_RIGHT: out->spreads = 2; break;
            default: break;
        }
    }
    const size_t n = lp_document_metadata(c->doc, "Title", nullptr, 0);
    if (n > 0) {
        std::string title(n + 1, '\0');
        lp_document_metadata(c->doc, "Title", title.data(), title.size());
        copyUtf8(title.c_str(), out->title, sizeof out->title);
    }
    return 1;
}

lpr_file_state lpr_canvas_file_state(lpr_canvas* c) {
    if (!c) return LPR_FILE_UNKNOWN;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc) return LPR_FILE_UNKNOWN;
    switch (lp_document_file_state(c->doc)) {
        case LP_FILE_UNCHANGED: return LPR_FILE_UNCHANGED;
        case LP_FILE_CHANGED: return LPR_FILE_CHANGED;
        case LP_FILE_MISSING: return LPR_FILE_MISSING;
        default: return LPR_FILE_UNKNOWN;
    }
}

int lpr_canvas_layer_rows(lpr_canvas* c) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->layers) return 0;
    const int rows = lp_layers_row_count(c->layers);
    return rows > 0 ? rows : lp_layers_count(c->layers);  // no panel order: every layer, flat
}

void lpr_layer_row_init(lpr_layer_row* row) {
    if (!row) return;
    std::memset(row, 0, sizeof *row);
    row->size = sizeof *row;
    row->layer = -1;
}

int lpr_canvas_layer_row(lpr_canvas* c, int index, lpr_layer_row* out) {
    if (!c || !out || out->size < sizeof(lpr_layer_row)) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->layers || index < 0) return 0;
    lp_layer_row row;
    lp_layer_row_init(&row);
    if (lp_layers_row_count(c->layers) > 0) {
        if (lp_layers_get_row(c->layers, index, &row) != LP_OK) return 0;
    } else {
        if (index >= lp_layers_count(c->layers)) return 0;
        row.layer = index;
    }
    out->layer = row.layer;
    out->depth = row.depth;
    out->visible = out->locked = 0;
    const char* name = row.label ? row.label : "";
    if (row.layer >= 0) {
        lp_layer layer;
        lp_layer_init(&layer);
        if (lp_layers_get(c->layers, row.layer, &layer) != LP_OK) return 0;
        name = layer.name ? layer.name : "";
        out->visible = layer.visible ? 1 : 0;
        out->locked = layer.locked ? 1 : 0;
    }
    copyUtf8(name, out->name, sizeof out->name);
    return 1;
}

void lpr_canvas_set_layer_visible(lpr_canvas* c, int layer, int visible) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        if (!c->layers || layer < 0 || layer >= lp_layers_count(c->layers)) return;
        if (lp_layers_set_visible(c->layers, layer, visible ? 1 : 0) != LP_OK) return;
        c->layersChanged = true;
        c->viewRenderDirty = true;  // the view draws again; the old tiles show meanwhile
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

void lpr_canvas_reset_layers(lpr_canvas* c) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        if (!c->layers || lp_layers_apply_config(c->layers, -1) != LP_OK) return;
        c->layersChanged = false;   // as the document says again
        c->viewRenderDirty = true;  // the view draws again; the old tiles show meanwhile
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

namespace {

// The comment a public index names: the list's, or the last tapped one.
bool commentAt(lpr_canvas* c, int index, Comment* out) {
    if (index == LPR_COMMENT_TAPPED) {
        std::lock_guard<std::mutex> lock(c->linkMutex);
        if (c->pendingComment.page < 0) return false;
        *out = c->pendingComment;
        return true;
    }
    return c->comments->get(index, out);
}

}  // namespace

void lpr_comments_state_init(lpr_comments_state* s) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
}

void lpr_canvas_comments_load(lpr_canvas* c) {
    if (!c) return;
    std::lock_guard<std::mutex> lock(c->docMutex);
    if (!c->doc) return;
    std::vector<lp_page_box> boxes;
    for (const PageSpec& p : c->pages) boxes.push_back(p.box);
    c->comments->start(c->doc, std::move(boxes), c->docGeneration);
}

void lpr_canvas_comments_state(lpr_canvas* c, lpr_comments_state* out) {
    if (!c || !out || out->size < sizeof(lpr_comments_state)) return;
    out->active = c->comments->active() ? 1 : 0;
    out->done = c->comments->done() ? 1 : 0;
    out->count = c->comments->count();
    out->pages_scanned = c->comments->pagesScanned();
}

void lpr_comment_init(lpr_comment* comment) {
    if (!comment) return;
    std::memset(comment, 0, sizeof *comment);
    comment->size = sizeof *comment;
    comment->page = -1;
}

int lpr_canvas_comment(lpr_canvas* c, int index, lpr_comment* out) {
    if (!c || !out || out->size < sizeof(lpr_comment)) return 0;
    Comment m;
    if (!commentAt(c, index, &m)) return 0;
    out->page = m.page;
    out->replies = int(m.replies.size());
    out->has_color = m.hasColor ? 1 : 0;
    out->color = m.color;
    copyUtf8(m.type.c_str(), out->type, sizeof out->type);
    copyUtf8(m.author.c_str(), out->author, sizeof out->author);
    copyUtf8(m.subject.c_str(), out->subject, sizeof out->subject);
    copyUtf8(m.date.c_str(), out->date, sizeof out->date);
    copyUtf8(m.state.c_str(), out->state, sizeof out->state);
    return 1;
}

void lpr_comment_reply_init(lpr_comment_reply* reply) {
    if (!reply) return;
    std::memset(reply, 0, sizeof *reply);
    reply->size = sizeof *reply;
}

int lpr_canvas_comment_reply(lpr_canvas* c, int index, int reply, lpr_comment_reply* out) {
    if (!c || !out || out->size < sizeof(lpr_comment_reply)) return 0;
    Comment m;
    if (!commentAt(c, index, &m) || reply < 0 || size_t(reply) >= m.replies.size()) return 0;
    copyUtf8(m.replies[size_t(reply)].author.c_str(), out->author, sizeof out->author);
    copyUtf8(m.replies[size_t(reply)].date.c_str(), out->date, sizeof out->date);
    return 1;
}

size_t lpr_canvas_comment_text(lpr_canvas* c, int index, int reply, char* buf, size_t cap) {
    if (buf && cap > 0) buf[0] = '\0';
    if (!c) return 0;
    Comment m;
    if (!commentAt(c, index, &m)) return 0;
    const std::string* text = &m.contents;
    if (reply >= 0) {
        if (size_t(reply) >= m.replies.size()) return 0;
        text = &m.replies[size_t(reply)].contents;
    }
    if (buf && cap > 0) copyUtf8(text->c_str(), buf, cap);
    return text->size();
}

void lpr_canvas_comment_show(lpr_canvas* c, int index) {
    if (!c) return;
    Comment m;
    if (!commentAt(c, index, &m)) return;
    command(c, [&](Camera& cam) {
        if (m.page < 0 || m.page >= c->layout.count()) return;
        c->markedPage = m.page;
        c->markedArea = m.area;
        // Continuous: the comment a third of the way down the screen.
        const double screen = cam.viewHeight() / cam.zoom() / std::max(1.0, c->layout.page(m.page).h);
        cam.goToPoint(m.page, float(std::max(0.0, m.area.y - screen / 3)));
        c->refreshWanted = true;
    });
}

void lpr_canvas_comment_unmark(lpr_canvas* c) {
    if (!c) return;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        if (c->markedPage < 0) return;
        c->markedPage = -1;
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

// ---- ink ---------------------------------------------------------------------------------------------

namespace {

constexpr double kPenLightest = 0.35;  // the pen's width without pressure, as a share of its full width
constexpr double kInkStepPx = 0.75;    // samples closer than this to the last one kept are dropped
constexpr double kEraserDp = 10;       // the eraser's radius

float channel01(uint32_t rgb, int shift) {
    return float((rgb >> shift) & 0xFF) / 255.f;
}

// inputMutex held. The page under a point of the screen and the point in its units; -1 off the pages.
int pageUnder(lpr_canvas* c, double sx, double sy, double* px, double* py) {
    const Camera& cam = c->camera;
    if (c->layout.count() == 0 || c->pages.size() != size_t(c->layout.count())) return -1;
    const double x = cam.x() + sx / cam.zoom(), y = cam.y() + sy / cam.zoom();
    int first = 0, last = -1;
    c->layout.pagesIn({x - 0.5, y - 0.5, 1, 1}, &first, &last);
    for (int i = first; i <= last; ++i) {
        const Rect& r = c->layout.page(i);
        if (x < r.x || x > r.right() || y < r.y || y > r.bottom()) continue;
        pagePoint(c->pages[size_t(i)].box, (x - r.x) / r.w, (y - r.y) / r.h, px, py);
        return i;
    }
    return -1;
}

// Page units per layout unit of a page.
double unitsPerLayout(const lpr_canvas* c, int page) {
    return c->pages[size_t(page)].width / std::max(1e-9, c->layout.page(page).w);
}

// The colour a stroke is shown in before its page is drawn again: as the engine's look draws it.
uint32_t lookedColour(uint32_t rgb, bool night, uint32_t paper) {
    float r = channel01(rgb, 16), g = channel01(rgb, 8), b = channel01(rgb, 0);
    if (night) {  // lightness inverted, hue and saturation kept (HSL)
        const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), l = (mx + mn) / 2;
        const float nl = 1 - l, shift = nl - l;
        r = std::clamp(r + shift, 0.f, 1.f), g = std::clamp(g + shift, 0.f, 1.f), b = std::clamp(b + shift, 0.f, 1.f);
    } else {
        r *= channel01(paper, 16), g *= channel01(paper, 8), b *= channel01(paper, 0);
    }
    auto byte = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.f, 1.f) * 255)); };
    return byte(r) << 16 | byte(g) << 8 | byte(b);
}

// Compositor. A stroke over its page on screen.
void drawInk(lpr_canvas* c, const InkRecord& r, const Rect& view, double z, bool night, uint32_t paper) {
    if (!c->backend || r.page < 0 || r.page >= c->layout.count() || r.points.empty()) return;
    const Rect& pr = c->layout.page(r.page);
    const PageSpec& spec = c->pages[size_t(r.page)];
    const double scale = z / unitsPerLayout(c, r.page);  // page units -> pixels
    std::vector<InkPoint> px;
    px.reserve(r.points.size());
    for (const InkPoint& p : r.points) {
        double u, v;
        pageFraction(spec.box, p.x, p.y, &u, &v);
        px.push_back({(pr.x + u * pr.w - view.x) * z, (pr.y + v * pr.h - view.y) * z, std::max(1.0, p.w * scale)});
    }
    std::vector<float> tri;
    strokeTriangles(px, &tri);
    const int n = int(tri.size() / 2);
    const uint32_t rgb = lookedColour(r.style.color, night, paper);
    const float opacity = std::clamp(r.style.opacity, 0.f, 1.f);
    if (r.tool == LPR_TOOL_HIGHLIGHTER && !night) {
        // Multiplied over paper: white goes to the colour by the opacity, darker stays (min of the two).
        auto mix = [&](int shift) {
            return uint32_t(std::lround(255 - opacity * (255 - float((rgb >> shift) & 0xFF)))) << shift;
        };
        c->backend->drawTriangles(tri.data(), n, 0xFF000000u | mix(16) | mix(8) | mix(0), true);
    } else {
        c->backend->drawTriangles(tri.data(), n, uint32_t(std::lround(opacity * 255)) << 24 | rgb, false);
    }
}

// Compositor, docMutex held: the tiles of a page edited since the last frame are kept over the new ones.
void keepEditedTiles(lpr_canvas* c, int page) {
    for (auto it = c->gpu.begin(); it != c->gpu.end();) {
        if (it->second.page != page) {
            ++it;
            continue;
        }
        c->edited.push_back(it->second);
        c->gpuBytes -= it->second.bytes;
        it = c->gpu.erase(it);
    }
}

int editError(lpr_canvas* c, lp_status s) {
    if (s == LP_OK) return 0;
    if (s == LP_ERR_READ_ONLY) {
        c->readOnly = true;
        return LPR_EDIT_ERROR_READ_ONLY;
    }
    return LPR_EDIT_ERROR_FAILED;
}

// docMutex held. Puts a stroke in the document as an ink annotation.
lp_status addInk(lpr_canvas* c, const std::shared_ptr<InkRecord>& r) {
    if (!c->doc || r->page < 0 || r->page >= int(c->pages.size()) || r->points.empty()) return LP_ERR_ARGUMENT;
    std::vector<float> xy, widths;
    xy.reserve(r->points.size() * 2);
    widths.reserve(r->points.size());
    for (const InkPoint& p : r->points) {
        xy.push_back(float(p.x));
        xy.push_back(float(p.y));
        widths.push_back(float(p.w));
    }
    lp_ink_stroke stroke{xy.data(), r->tool == LPR_TOOL_PEN ? widths.data() : nullptr, int(r->points.size())};
    lp_ink_style st;
    lp_ink_style_init(&st);
    st.color[0] = channel01(r->style.color, 16);
    st.color[1] = channel01(r->style.color, 8);
    st.color[2] = channel01(r->style.color, 0);
    st.width = r->style.width;
    st.opacity = std::clamp(r->style.opacity, 0.f, 1.f);
    st.blend = r->tool == LPR_TOOL_HIGHLIGHTER ? LP_INK_MULTIPLY : LP_INK_NORMAL;
    char id[LP_ANNOT_ID_MAX] = {};
    const lp_status s = lp_document_add_ink(c->doc, r->page, &stroke, 1, &st, id, sizeof id);
    if (s != LP_OK) return s;
    r->id = id;
    r->told = false;
    c->inks[r->id] = r;
    c->inkShown.push_back(r);
    c->editedPages.push_back(r->page);
    return LP_OK;
}

// docMutex held. Takes an annotation out of the document.
lp_status removeAnnot(lpr_canvas* c, int page, const std::string& id) {
    if (!c->doc || id.empty()) return LP_ERR_ARGUMENT;
    const lp_status s = lp_document_delete_annot(c->doc, page, id.c_str());
    if (s != LP_OK) return s;
    auto it = c->inks.find(id);
    if (it != c->inks.end()) {
        std::shared_ptr<InkRecord> r = it->second;
        c->inks.erase(it);
        r->id.clear();
        c->inkShown.erase(std::remove(c->inkShown.begin(), c->inkShown.end(), r), c->inkShown.end());
    }
    c->editedPages.push_back(page);
    return LP_OK;
}

// docMutex held. Removes the ink under a point (page units, radius in page units). Strokes of this session are
// hit along their outline and can be undone; older ones by their rectangle, and not brought back by undo
// (their points cannot be read back yet).
int eraseAt(lpr_canvas* c, int page, double x, double y, double radius, bool* changed) {
    if (!c->doc) return 0;
    const uint64_t generation = lp_document_page_generation(c->doc, page);
    if (page != c->inkPage || generation != c->inkPageGeneration) {
        c->inkPage = page;
        c->inkPageGeneration = generation;
        c->inkPageAnnots.clear();
        lp_load_options lo;
        lp_load_options_init(&lo);
        lp_page* p = nullptr;
        lp_annots* annots = nullptr;
        if (lp_page_load(c->doc, page, &lo, &p) == LP_OK && lp_page_annots(p, &annots) == LP_OK) {
            for (int i = 0; i < lp_annots_count(annots); ++i) {
                lp_annot a;
                lp_annot_init(&a);
                if (lp_annots_get(annots, i, &a) != LP_OK || !a.type || std::strcmp(a.type, "Ink") != 0) continue;
                if (!a.name || !*a.name || (a.flags & (LP_ANNOT_LOCKED | LP_ANNOT_READ_ONLY))) continue;
                c->inkPageAnnots.push_back({a.name, Rect{std::min(a.x0, a.x1), std::min(a.y0, a.y1),
                                                         std::abs(a.x1 - a.x0), std::abs(a.y1 - a.y0)}});
            }
        }
        if (annots) lp_annots_close(annots);
        if (p) lp_page_close(p);
    }
    int error = 0;
    std::vector<std::string> hit;
    for (auto it = c->inkPageAnnots.rbegin(); it != c->inkPageAnnots.rend(); ++it) {
        auto known = c->inks.find(it->first);
        const bool near = known != c->inks.end() ? strokeDistance(known->second->points, x, y) <= radius
                                                 : x >= it->second.x - radius && x <= it->second.right() + radius &&
                                                       y >= it->second.y - radius && y <= it->second.bottom() + radius;
        if (near) hit.push_back(it->first);
    }
    for (const std::string& id : hit) {
        auto known = c->inks.find(id);
        std::shared_ptr<InkRecord> r = known != c->inks.end() ? known->second : nullptr;
        const lp_status s = removeAnnot(c, page, id);
        if (s != LP_OK) {
            error = editError(c, s);
            break;
        }
        *changed = true;
        if (r) {
            c->undo.push_back({false, r});
            c->redo.clear();
        }
    }
    return error;
}

void notifyEdit(lpr_canvas* c, int error) {
    if (c->options.wake) c->options.wake(c->options.wake_user);
    if (c->options.event) c->options.event(c->options.event_user, LPR_EVENT_EDIT, error);
}

}  // namespace

void lpr_ink_style_init(lpr_ink_style* s, lpr_tool tool) {
    if (!s) return;
    std::memset(s, 0, sizeof *s);
    s->size = sizeof *s;
    if (tool == LPR_TOOL_HIGHLIGHTER) {
        s->color = 0xFFD400;
        s->width = 12;
        s->opacity = 0.35f;
    } else {
        s->color = 0x000000;
        s->width = 1.5f;
        s->opacity = 1;
    }
}

void lpr_canvas_set_tool(lpr_canvas* c, lpr_tool tool, const lpr_ink_style* style) {
    if (!c) return;
    lpr_ink_style s;
    if (style && style->size >= sizeof(lpr_ink_style)) {
        s = *style;
    } else {
        lpr_ink_style_init(&s, tool);
    }
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        if (tool != c->tool) c->live = InkLive{};
        c->tool = tool;
        c->inkStyle = s;
        c->refreshWanted = true;
    }
    if (c->options.wake) c->options.wake(c->options.wake_user);
}

int lpr_canvas_stylus(lpr_canvas* c, lpr_stylus_phase phase, float x, float y, float pressure, int eraser,
                      int64_t timeNs) {
    (void)timeNs;
    if (!c) return 0;
    // A sample that is not a point is dropped (a stroke's end still ends it, where the last sample was).
    const bool point = std::isfinite(x) && std::isfinite(y);
    if (!std::isfinite(pressure)) pressure = -1;
    // Erasing and the end of a stroke edit the document: docMutex first (lock order), only then.
    bool erasing;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        if (c->tool == LPR_TOOL_NONE && !c->live.active) return 0;
        erasing = phase == LPR_STYLUS_DOWN ? (eraser || c->tool == LPR_TOOL_ERASER) : c->live.erasing;
        if (!c->live.active && phase != LPR_STYLUS_DOWN) return 1;  // a stroke that did not start on a page
    }
    const bool edits = erasing || phase == LPR_STYLUS_UP;
    std::unique_lock<std::mutex> docLock(c->docMutex, std::defer_lock);
    if (edits) docLock.lock();
    bool changed = false;
    int error = 0;
    {
        std::lock_guard<std::mutex> lock(c->inputMutex);
        InkLive& live = c->live;
        if (phase == LPR_STYLUS_DOWN) {
            live = InkLive{};
            double px, py;
            const int page = point ? pageUnder(c, x, y, &px, &py) : -1;
            if (page < 0) return 1;
            live.active = true;
            live.erasing = erasing;
            live.tool = erasing ? LPR_TOOL_ERASER : c->tool;
            live.stroke.page = page;
            live.stroke.tool = live.tool;
            live.stroke.style = c->inkStyle;
            live.stroke.style.width = float(c->inkStyle.width * unitsPerLayout(c, page));  // page units from now
        }
        if (!live.active) return 1;
        if (!point) {
            if (phase == LPR_STYLUS_MOVE) return 1;
            if (live.erasing) {
                live = InkLive{};
                return 1;
            }
            x = float(live.lastX), y = float(live.lastY);
        }
        const int page = live.stroke.page;
        double px, py;
        screenToPage(c, page, x, y, &px, &py);  // outside the page too: a stroke may leave it
        if (live.erasing) {
            if (c->readOnly) {
                error = LPR_EDIT_ERROR_READ_ONLY;
            } else if (phase != LPR_STYLUS_CANCEL) {
                const double radius = kEraserDp * c->options.density / c->camera.zoom() * unitsPerLayout(c, page);
                error = eraseAt(c, page, px, py, radius, &changed);
            }
        } else if (phase != LPR_STYLUS_CANCEL) {
            const bool moved = live.stroke.points.empty() || std::hypot(x - live.lastX, y - live.lastY) >= kInkStepPx;
            if (moved || phase == LPR_STYLUS_UP) {
                const float full = live.stroke.style.width;
                const double w =
                    live.tool == LPR_TOOL_PEN && pressure >= 0
                        ? full * (kPenLightest + (1 - kPenLightest) * std::clamp(double(pressure), 0.0, 1.0))
                        : full;
                live.stroke.points.push_back({px, py, w});
                live.lastX = x, live.lastY = y;
            }
        }
        if (phase == LPR_STYLUS_UP && !live.erasing) {
            auto r = std::make_shared<InkRecord>(std::move(live.stroke));
            if (c->readOnly) {
                error = LPR_EDIT_ERROR_READ_ONLY;
            } else {
                const lp_status s = addInk(c, r);
                error = editError(c, s);
                if (s == LP_OK) {
                    c->undo.push_back({true, r});
                    c->redo.clear();
                    changed = true;
                }
            }
        }
        if (phase == LPR_STYLUS_UP || phase == LPR_STYLUS_CANCEL) live = InkLive{};
        c->refreshWanted = true;
    }
    if (docLock.owns_lock()) docLock.unlock();
    if (changed || error) {
        notifyEdit(c, error);
    } else if (c->options.wake) {
        c->options.wake(c->options.wake_user);
    }
    return 1;
}

unsigned lpr_canvas_edit_state(lpr_canvas* c) {
    if (!c) return 0;
    std::lock_guard<std::mutex> lock(c->docMutex);
    unsigned s = 0;
    if (!c->undo.empty()) s |= LPR_EDIT_CAN_UNDO;
    if (!c->redo.empty()) s |= LPR_EDIT_CAN_REDO;
    if (c->doc && lp_document_is_dirty(c->doc)) s |= LPR_EDIT_DIRTY;
    if (c->readOnly) s |= LPR_EDIT_READ_ONLY;
    return s;
}

namespace {

// Undo (from undo to redo) or redo (the other way).
void step(lpr_canvas* c, bool undoing) {
    int error = 0;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        auto& from = undoing ? c->undo : c->redo;
        auto& to = undoing ? c->redo : c->undo;
        if (from.empty()) return;
        InkEdit e = from.back();
        // Undoing an addition removes the stroke; undoing a removal puts it back (as a new annotation).
        const bool add = e.added != undoing;
        const lp_status s = add ? addInk(c, e.ink) : removeAnnot(c, e.ink->page, e.ink->id);
        error = editError(c, s);
        if (s == LP_OK) {
            from.pop_back();
            to.push_back(e);
        }
    }
    notifyEdit(c, error);
}

}  // namespace

void lpr_canvas_undo(lpr_canvas* c) {
    if (c) step(c, true);
}

void lpr_canvas_redo(lpr_canvas* c) {
    if (c) step(c, false);
}

lpr_status lpr_canvas_save(lpr_canvas* c, const char* path) {
    if (!c || !path) return LPR_ERR_ARGUMENT;
    lp_status s;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        if (!c->doc) return LPR_ERR_ARGUMENT;
        s = lp_document_save(c->doc, path);
    }
    notifyEdit(c, 0);
    return lpr_status_from_engine(s);
}

lpr_status lpr_canvas_save_fd(lpr_canvas* c, int fd, int append) {
    if (!c || fd < 0) return LPR_ERR_ARGUMENT;
    lp_status s;
    {
        std::lock_guard<std::mutex> lock(c->docMutex);
        if (!c->doc) return LPR_ERR_ARGUMENT;
        s = lp_document_save_fd(c->doc, fd, append ? uint32_t{LP_SAVE_APPEND} : 0u);
    }
    notifyEdit(c, 0);
    return lpr_status_from_engine(s);
}
