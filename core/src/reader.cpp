// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "laminapdf_reader/reader.h"

#include <laminapdf/laminapdf.h>

#include "core_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <vector>

struct lpr_core {
    lp_context* engine = nullptr;
};

struct lpr_thumbnail {
    int width = 0, height = 0;
    std::vector<unsigned char> pixels;
};

namespace {

lpr_status fromEngine(lp_status s) {
    switch (s) {
        case LP_OK: return LPR_OK;
        case LP_ERR_ARGUMENT: return LPR_ERR_ARGUMENT;
        case LP_ERR_IO: return LPR_ERR_IO;
        case LP_ERR_FORMAT: return LPR_ERR_FORMAT;
        case LP_ERR_PASSWORD: return LPR_ERR_PASSWORD;
        case LP_ERR_MEMORY: return LPR_ERR_MEMORY;
        case LP_ERR_READ_ONLY: return LPR_ERR_READ_ONLY;
        default: return LPR_ERR_INTERNAL;
    }
}

bool validSummary(const lpr_document_summary* s) {
    return s && s->size >= sizeof(lpr_document_summary);
}

lpr_status summarize(lp_document* doc, lpr_document_summary* out) {
    lp_document_info info;
    lp_document_info_init(&info);
    lp_status s = lp_document_get_info(doc, &info);
    if (s == LP_OK) s = lp_document_fingerprint(doc, out->fingerprint);
    if (s == LP_OK) {
        out->page_count = info.page_count;
        out->encrypted = info.encrypted;
        out->repaired = info.repaired;
    }
    lp_document_close(doc);
    return fromEngine(s);
}

// The picture the file stores for its first page, when it has enough detail for this width; closes the document
// when it is used.
bool embeddedThumbnail(lp_document* doc, int width, lpr_thumbnail** out) {
    int w = 0, h = 0;
    if (lp_document_thumbnail_size(doc, 0, &w, &h) != LP_OK || w <= 0 || h <= 0) return false;
    if (w * 4 < width * 3) return false;  // scaled up by more than a third: drawing the page looks better
    auto* t = new (std::nothrow) lpr_thumbnail;
    if (!t) return false;
    t->width = width;
    t->height = std::clamp(int(std::lround(double(width) * h / w)), 1, width * 8);
    t->pixels.assign(size_t(t->width) * size_t(t->height) * 4, 0xFF);
    lp_bitmap bm{t->pixels.data(), t->width, t->height, size_t(t->width) * 4, LP_PIXEL_NATIVE};
    if (lp_document_thumbnail(doc, 0, &bm) != LP_OK) {
        delete t;
        return false;
    }
    lp_document_close(doc);
    *out = t;
    return true;
}

// The first page's picture: the one the file stores if it is good enough (no page is loaded), else the page
// drawn. Closes the document.
lpr_status thumbnail(lp_document* doc, int width, lpr_thumbnail** out) {
    if (embeddedThumbnail(doc, width, out)) return LPR_OK;
    lp_page* page = nullptr;
    lp_load_options lo;
    lp_load_options_init(&lo);
    lo.text = 0;  // only the picture
    lp_status s = lp_page_load(doc, 0, &lo, &page);
    lp_page_box box;
    lp_page_box_init(&box);
    if (s == LP_OK) s = lp_page_get_box(page, &box);
    auto* t = s == LP_OK ? new (std::nothrow) lpr_thumbnail : nullptr;
    if (s == LP_OK && !t) s = LP_ERR_MEMORY;
    if (s == LP_OK) {
        t->width = width;
        t->height = std::clamp(lp_fit_height(&box, width), 1, width * 8);
        t->pixels.assign(size_t(t->width) * size_t(t->height) * 4, 0xFF);
        lp_render_params rp;
        lp_render_params_init(&rp);
        lp_fit_matrix(&box, width, 1, rp.matrix);
        rp.background = 0xFFFFFFFFu;
        lp_bitmap bm{t->pixels.data(), t->width, t->height, size_t(t->width) * 4, LP_PIXEL_NATIVE};
        s = lp_page_render(page, &rp, &bm);
    }
    lp_page_close(page);
    lp_document_close(doc);
    if (s != LP_OK) {
        delete t;
        return fromEngine(s);
    }
    *out = t;
    return LPR_OK;
}

constexpr size_t kEngineCacheBytes = size_t(64) << 20;  // decoded images kept per document

}  // namespace

extern "C" {

lp_context* lpr_core_engine(lpr_core* core) {
    return core ? core->engine : nullptr;
}

lpr_status lpr_status_from_engine(lp_status s) {
    return fromEngine(s);
}

const char* lpr_version_string(void) {
    return LPR_VERSION_STRING;
}

const char* lpr_engine_version_string(void) {
    return lp_version_string();
}

lpr_status lpr_core_create(lpr_core** out) {
    return lpr_core_create_with(nullptr, out);
}

void lpr_core_options_init(lpr_core_options* options) {
    if (!options) return;
    std::memset(options, 0, sizeof *options);
    options->size = sizeof *options;
}

lpr_status lpr_core_create_with(const lpr_core_options* options, lpr_core** out) {
    if (!out || (options && options->size < sizeof(lpr_core_options))) return LPR_ERR_ARGUMENT;
    *out = nullptr;
    auto* core = new (std::nothrow) lpr_core;
    if (!core) return LPR_ERR_MEMORY;
    lp_context_options o;
    lp_context_options_init(&o);
    o.cache_budget = kEngineCacheBytes;  // decoded images per document; without a budget they stay until trimmed
    if (options && options->cache_dir && *options->cache_dir) {
        o.disk_cache_dir = options->cache_dir;
        o.disk_cache_limit = options->cache_limit;
    }
    if (options && options->font_dir && *options->font_dir) o.font_dir = options->font_dir;
#ifdef __ANDROID__
    // Substitutes for fonts that are not embedded: the engine tries Liberation names, then this
    // directory's system fonts (Roboto, NotoSerif, DroidSansMono).
    else o.font_dir = "/system/fonts";
#endif
    lp_status s = lp_context_create(&o, &core->engine);
    if (s != LP_OK) {
        delete core;
        return fromEngine(s);
    }
    *out = core;
    return LPR_OK;
}

void lpr_core_clear_cache(lpr_core* core) {
    if (core) lp_context_clear_disk_cache(core->engine);
}

uint64_t lpr_core_cache_usage(lpr_core* core) {
    return core ? lp_context_disk_cache_usage(core->engine) : 0;
}

void lpr_core_destroy(lpr_core* core) {
    if (!core) return;
    lp_context_destroy(core->engine);
    delete core;
}

void lpr_document_summary_init(lpr_document_summary* summary) {
    if (!summary) return;
    std::memset(summary, 0, sizeof *summary);
    summary->size = sizeof *summary;
}

lpr_status lpr_summarize_file(lpr_core* core, const char* path, const char* password, lpr_document_summary* out) {
    if (!core || !path || !validSummary(out)) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    lp_status s = lp_document_open_file(core->engine, path, password, &doc);
    if (s != LP_OK) return fromEngine(s);
    return summarize(doc, out);
}

lpr_status lpr_summarize_memory(lpr_core* core, const void* data, size_t length, const char* password,
                                lpr_document_summary* out) {
    if (!core || !data || !validSummary(out)) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    lp_status s = lp_document_open_memory(core->engine, data, length, password, nullptr, nullptr, &doc);
    if (s != LP_OK) return fromEngine(s);
    return summarize(doc, out);
}

lpr_status lpr_thumbnail_file(lpr_core* core, const char* path, const char* password, int width, lpr_thumbnail** out) {
    if (out) *out = nullptr;
    if (!core || !path || !out || width < 1 || width > 4096) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    lp_status s = lp_document_open_file(core->engine, path, password, &doc);
    if (s != LP_OK) return fromEngine(s);
    return thumbnail(doc, width, out);
}

lpr_status lpr_thumbnail_fd(lpr_core* core, int fd, const char* password, int width, lpr_thumbnail** out) {
    if (out) *out = nullptr;
    if (!core || fd < 0 || !out || width < 1 || width > 4096) return LPR_ERR_ARGUMENT;
    lp_document* doc = nullptr;
    lp_status s = lp_document_open_fd(core->engine, fd, password, &doc);
    if (s != LP_OK) return fromEngine(s);
    return thumbnail(doc, width, out);
}

void lpr_thumbnail_close(lpr_thumbnail* t) {
    delete t;
}

int lpr_thumbnail_width(const lpr_thumbnail* t) {
    return t ? t->width : 0;
}

int lpr_thumbnail_height(const lpr_thumbnail* t) {
    return t ? t->height : 0;
}

const void* lpr_thumbnail_pixels(const lpr_thumbnail* t) {
    return t ? t->pixels.data() : nullptr;
}

}  // extern "C"
