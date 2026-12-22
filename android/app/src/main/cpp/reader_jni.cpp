// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// JNI for com.laminapdf.reader.NativeCanvas. The canvas asks for frames from any thread; those requests go
// through a pipe watched by the main thread's looper, so only the main thread calls back into Java. Events
// come on the UI thread, inside the calls that cause them.
#include <android/looper.h>
#include <fcntl.h>
#include <jni.h>
#include <laminapdf/laminapdf.h>
#include <laminapdf_reader/canvas.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace {

struct Bridge {
    JavaVM* vm = nullptr;
    jobject listener = nullptr;  // global reference to the NativeCanvas
    jmethodID requestFrame = nullptr;
    jmethodID onEvent = nullptr;
    ALooper* looper = nullptr;
    int pipe[2] = {-1, -1};
    std::atomic<bool> pending{false};
    lpr_core* core = nullptr;
    lpr_canvas* canvas = nullptr;
    lp_cancel* searchCancel = nullptr;
    jmethodID onSearchResult = nullptr;
};

// Called on the canvas's search thread: results go back to Kotlin, which posts them to the main thread.
int searchResult(void* user, int page, int matchIndex, int matchCount, const char* snippet, int offset, int length) {
    auto* b = static_cast<Bridge*>(user);
    if (!b->vm || !b->listener || !b->onSearchResult) return 0;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (b->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (b->vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return 0;
        attached = true;
    }
    jint result = 0;
    jstring js = env->NewStringUTF(snippet ? snippet : "");
    if (js) {
        result = env->CallIntMethod(b->listener, b->onSearchResult, jint(page), jint(matchIndex), jint(matchCount), js,
                                    jint(offset), jint(length));
        env->DeleteLocalRef(js);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            result = 1;
        }
    }
    if (attached) b->vm->DetachCurrentThread();
    return int(result);
}

lpr_search_options searchOptions(jint flags) {
    lpr_search_options o;
    lpr_search_options_init(&o);
    o.match_case = (flags & 1) != 0;
    o.match_diacritics = (flags & 2) != 0;
    o.whole_word = (flags & 4) != 0;
    return o;
}

void wake(void* user) {
    auto* b = static_cast<Bridge*>(user);
    if (b->pending.exchange(true)) return;  // one request is enough until it is served
    const char one = 1;
    [[maybe_unused]] ssize_t n = write(b->pipe[1], &one, 1);
}

int onPipe(int fd, int, void* user) {
    auto* b = static_cast<Bridge*>(user);
    char buf[64];
    while (read(fd, buf, sizeof buf) > 0) {
    }
    b->pending = false;
    JNIEnv* env = nullptr;
    if (b->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK && b->listener)
        env->CallVoidMethod(b->listener, b->requestFrame);
    return 1;  // keep watching
}

void event(void* user, lpr_canvas_event e, int value) {
    auto* b = static_cast<Bridge*>(user);
    JNIEnv* env = nullptr;
    if (b->vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK && b->listener)
        env->CallVoidMethod(b->listener, b->onEvent, jint(e), jint(value));
}

Bridge* bridge(jlong handle) {
    return reinterpret_cast<Bridge*>(handle);
}

}  // namespace

extern "C" {

JNIEXPORT jlong JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCreate(JNIEnv* env, jobject self, jfloat density,
                                                                            jlong cacheBytes,
                                                                            jlong pageCacheBytes, jstring cacheDir,
                                                                            jlong cacheLimit, jint tileSize) {
    auto* b = new Bridge;
    env->GetJavaVM(&b->vm);
    b->listener = env->NewGlobalRef(self);
    b->requestFrame = env->GetMethodID(env->GetObjectClass(self), "requestFrame", "()V");
    b->onEvent = env->GetMethodID(env->GetObjectClass(self), "onEvent", "(II)V");
    b->onSearchResult = env->GetMethodID(env->GetObjectClass(self), "onSearchResult", "(IIILjava/lang/String;II)I");
    if (pipe2(b->pipe, O_NONBLOCK | O_CLOEXEC) != 0) b->pipe[0] = b->pipe[1] = -1;
    b->looper = ALooper_forThread();
    if (b->looper && b->pipe[0] >= 0) {
        ALooper_acquire(b->looper);
        ALooper_addFd(b->looper, b->pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, onPipe, b);
    }
    lpr_core_create(&b->core);
    lpr_canvas_options o;
    lpr_canvas_options_init(&o);
    o.density = density;
    o.cache_bytes = cacheBytes;
    o.page_cache_bytes = pageCacheBytes;
    o.wake = wake;
    o.wake_user = b;
    o.event = event;
    o.event_user = b;
    const char* cacheDirUtf = cacheDir ? env->GetStringUTFChars(cacheDir, nullptr) : nullptr;
    o.disk_cache_dir = cacheDirUtf;
    o.disk_cache_limit = cacheLimit > 0 ? uint64_t(cacheLimit) : 0;
    o.tile_size = tileSize > 0 ? tileSize : 0;  // 0 = the canvas default (512)
    lpr_canvas_create(b->core, &o, &b->canvas);
    if (cacheDirUtf) env->ReleaseStringUTFChars(cacheDir, cacheDirUtf);
    lp_cancel_create(&b->searchCancel);
    return reinterpret_cast<jlong>(b);
}

// After the GL thread has stopped.
JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeDestroy(JNIEnv* env, jobject, jlong h) {
    Bridge* b = bridge(h);
    lpr_canvas_gpu_detach(b->canvas, 1);
    lpr_canvas_destroy(b->canvas);
    lp_cancel_destroy(b->searchCancel);
    lpr_core_destroy(b->core);
    if (b->looper) {
        ALooper_removeFd(b->looper, b->pipe[0]);
        ALooper_release(b->looper);
    }
    if (b->pipe[0] >= 0) close(b->pipe[0]), close(b->pipe[1]);
    env->DeleteGlobalRef(b->listener);
    delete b;
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeOpenFd(JNIEnv* env, jobject, jlong h, jint fd,
                                                                          jstring password) {
    const char* pwd = password ? env->GetStringUTFChars(password, nullptr) : nullptr;
    const int status = lpr_canvas_open_fd(bridge(h)->canvas, fd, pwd);
    if (pwd) env->ReleaseStringUTFChars(password, pwd);
    return status;
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativePageCount(JNIEnv*, jobject, jlong h) {
    return lpr_canvas_page_count(bridge(h)->canvas);
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeGpuAttach(JNIEnv*, jobject, jlong h,
                                                                              jboolean lost) {
    Bridge* b = bridge(h);
    if (lost) lpr_canvas_gpu_detach(b->canvas, 1);
    return lpr_canvas_gpu_attach(b->canvas);
}

// With the context current, or after it was lost.
JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeGpuDetach(JNIEnv*, jobject, jlong h,
                                                                              jboolean lost) {
    lpr_canvas_gpu_detach(bridge(h)->canvas, lost ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeResize(JNIEnv*, jobject, jlong h, jint w, jint hh) {
    lpr_canvas_resize(bridge(h)->canvas, w, hh);
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeDraw(JNIEnv*, jobject, jlong h, jlong timeNs) {
    return jint(lpr_canvas_draw(bridge(h)->canvas, timeNs));
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetPaged(JNIEnv*, jobject, jlong h, jboolean on) {
    lpr_canvas_set_paged(bridge(h)->canvas, on ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetTapTurns(JNIEnv*, jobject, jlong h,
                                                                                jboolean on) {
    lpr_canvas_set_tap_turns(bridge(h)->canvas, on ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetTapMenu(JNIEnv*, jobject, jlong h,
                                                                               jboolean on) {
    lpr_canvas_set_tap_menu(bridge(h)->canvas, on ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetSpread(JNIEnv*, jobject, jlong h,
                                                                              jboolean on) {
    lpr_canvas_set_spread(bridge(h)->canvas, on ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeTurn(JNIEnv*, jobject, jlong h, jint delta) {
    lpr_canvas_turn(bridge(h)->canvas, delta);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeGoToPage(JNIEnv*, jobject, jlong h, jint page) {
    lpr_canvas_go_to_page(bridge(h)->canvas, page);
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCurrentPage(JNIEnv*, jobject, jlong h) {
    return lpr_canvas_current_page(bridge(h)->canvas);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeZoomBy(JNIEnv*, jobject, jlong h, jfloat f) {
    lpr_canvas_zoom_by(bridge(h)->canvas, f);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeFit(JNIEnv*, jobject, jlong h) {
    lpr_canvas_fit(bridge(h)->canvas);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetDisplay(JNIEnv*, jobject, jlong h,
                                                                               jboolean epaper, jint fullEvery,
                                                                               jboolean flash, jfloat darkness,
                                                                               jfloat saturation, jint previewMs,
                                                                               jboolean invert) {
    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    d.epaper = epaper ? 1 : 0;
    d.full_refresh_every = fullEvery;
    d.full_refresh_flash = flash ? 1 : 0;
    d.text_darkness = darkness;
    d.saturation = saturation;
    d.preview_interval_ms = previewMs;
    d.invert = invert ? 1 : 0;
    lpr_canvas_set_display(bridge(h)->canvas, &d);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeTrim(JNIEnv*, jobject, jlong h, jint level) {
    lpr_canvas_trim(bridge(h)->canvas, level);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeRefresh(JNIEnv*, jobject, jlong h, jboolean full) {
    lpr_canvas_refresh(bridge(h)->canvas, full ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeTouch(JNIEnv* env, jobject, jlong h, jint count,
                                                                          jintArray ids, jfloatArray xy, jlong timeNs,
                                                                          jboolean cancelled) {
    std::vector<jint> idv(size_t(count > 0 ? count : 0));
    std::vector<jfloat> xyv(size_t(count > 0 ? count * 2 : 0));
    if (count > 0) {
        env->GetIntArrayRegion(ids, 0, count, idv.data());
        env->GetFloatArrayRegion(xy, 0, count * 2, xyv.data());
    }
    lpr_canvas_touch(bridge(h)->canvas, count, idv.data(), xyv.data(), timeNs, cancelled);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeGoTo(JNIEnv*, jobject, jlong h, jint page,
                                                                         jfloat y) {
    lpr_canvas_go_to(bridge(h)->canvas, page, y);
}

// The outline: a native copy read in one pass (strings as UTF-8 bytes: titles may hold any character).
JNIEXPORT jlong JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeOutline(JNIEnv*, jobject, jlong h) {
    lpr_outline* o = nullptr;
    return lpr_canvas_outline(bridge(h)->canvas, &o) == LPR_OK ? reinterpret_cast<jlong>(o) : 0;
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeOutlineClose(JNIEnv*, jclass, jlong o) {
    lpr_outline_close(reinterpret_cast<lpr_outline*>(o));
}

JNIEXPORT jobjectArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeOutlineStrings(JNIEnv* env, jclass, jlong o,
                                                                                           jboolean labels) {
    const auto* outline = reinterpret_cast<const lpr_outline*>(o);
    const int n = lpr_outline_count(outline);
    jobjectArray out = env->NewObjectArray(n, env->FindClass("[B"), nullptr);
    for (int i = 0; out && i < n; ++i) {
        lpr_outline_item it;
        lpr_outline_item_init(&it);
        lpr_outline_get(outline, i, &it);
        const char* text = labels ? it.label : it.title;
        const jsize len = jsize(std::strlen(text));
        jbyteArray bytes = env->NewByteArray(len);
        if (!bytes) return nullptr;
        env->SetByteArrayRegion(bytes, 0, len, reinterpret_cast<const jbyte*>(text));
        env->SetObjectArrayElement(out, i, bytes);
        env->DeleteLocalRef(bytes);
    }
    return out;
}

// Five numbers per item: depth, parent, child count, open, page.
JNIEXPORT jintArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeOutlineInts(JNIEnv* env, jclass, jlong o) {
    const auto* outline = reinterpret_cast<const lpr_outline*>(o);
    const int n = lpr_outline_count(outline);
    std::vector<jint> v(static_cast<size_t>(n) * 5);
    for (int i = 0; i < n; ++i) {
        lpr_outline_item it;
        lpr_outline_item_init(&it);
        lpr_outline_get(outline, i, &it);
        const jint row[] = {it.depth, it.parent, it.child_count, it.open, it.page};
        std::copy(row, row + 5, v.begin() + i * 5);
    }
    jintArray out = env->NewIntArray(jsize(v.size()));
    if (out) env->SetIntArrayRegion(out, 0, jsize(v.size()), v.data());
    return out;
}

JNIEXPORT jfloatArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeOutlineYs(JNIEnv* env, jclass, jlong o) {
    const auto* outline = reinterpret_cast<const lpr_outline*>(o);
    const int n = lpr_outline_count(outline);
    std::vector<jfloat> v(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        lpr_outline_item it;
        lpr_outline_item_init(&it);
        lpr_outline_get(outline, i, &it);
        v[size_t(i)] = it.y;
    }
    jfloatArray out = env->NewFloatArray(n);
    if (out) env->SetFloatArrayRegion(out, 0, n, v.data());
    return out;
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeOutlineCurrent(JNIEnv*, jobject, jlong h, jlong o) {
    return lpr_canvas_outline_current(bridge(h)->canvas, reinterpret_cast<const lpr_outline*>(o));
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSearchStart(JNIEnv* env, jobject, jlong h,
                                                                                jstring query, jint flags, jint first,
                                                                                jint last) {
    Bridge* b = bridge(h);
    const char* utf = env->GetStringUTFChars(query, nullptr);
    if (!utf) return LPR_ERR_ARGUMENT;
    const lpr_search_options o = searchOptions(flags);
    lp_cancel_reset(b->searchCancel);
    const jint r = jint(lpr_canvas_search(b->canvas, utf, &o, first, last, searchResult, b, b->searchCancel));
    env->ReleaseStringUTFChars(query, utf);
    return r;
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSearchCancel(JNIEnv*, jobject, jlong h) {
    Bridge* b = bridge(h);
    if (b->searchCancel) lp_cancel_fire(b->searchCancel);
}

// Quads are 8 floats each: normalised to the displayed page.
JNIEXPORT jfloatArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeMatchQuads(JNIEnv* env, jobject, jlong h,
                                                                                      jint page, jstring query,
                                                                                      jint flags, jint matchIndex) {
    Bridge* b = bridge(h);
    const char* utf = env->GetStringUTFChars(query, nullptr);
    if (!utf) return env->NewFloatArray(0);
    const lpr_search_options o = searchOptions(flags);
    constexpr int kCap = 256;
    std::vector<float> quads(size_t(kCap) * 8);
    const int n = lpr_canvas_match_quads(b->canvas, page, utf, &o, matchIndex, quads.data(), kCap);
    env->ReleaseStringUTFChars(query, utf);
    jfloatArray out = env->NewFloatArray(jsize(n) * 8);
    if (out && n > 0) env->SetFloatArrayRegion(out, 0, jsize(n) * 8, quads.data());
    return out;
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetHighlight(JNIEnv* env, jobject, jlong h,
                                                                                 jint page, jfloatArray quads) {
    std::vector<float> v;
    if (quads) {
        const jsize n = env->GetArrayLength(quads);
        v.resize(size_t(n));
        if (n > 0) env->GetFloatArrayRegion(quads, 0, n, v.data());
    }
    lpr_canvas_set_highlight(bridge(h)->canvas, page, v.empty() ? nullptr : v.data(), int(v.size() / 8));
}

JNIEXPORT jstring JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeFingerprint(JNIEnv* env, jobject, jlong h) {
    char fp[65];
    fp[0] = 0;
    if (lpr_canvas_fingerprint(bridge(h)->canvas, fp) != LPR_OK) fp[0] = 0;
    return env->NewStringUTF(fp);
}

// page, x, y, zoom.
JNIEXPORT jfloatArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeViewPos(JNIEnv* env, jobject, jlong h) {
    int page = 0;
    float x = 0, y = 0, zoom = 1;
    lpr_canvas_view_pos(bridge(h)->canvas, &page, &x, &y, &zoom);
    const jfloat v[4] = {jfloat(page), x, y, zoom};
    jfloatArray out = env->NewFloatArray(4);
    if (out) env->SetFloatArrayRegion(out, 0, 4, v);
    return out;
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetPos(JNIEnv*, jobject, jlong h, jint page, jfloat x,
                                                                          jfloat y, jfloat zoom) {
    lpr_canvas_set_pos(bridge(h)->canvas, page, x, y, zoom);
}

JNIEXPORT jstring JNICALL Java_com_laminapdf_reader_NativeCanvas_nativePageLabel(JNIEnv* env, jobject, jlong h,
                                                                                 jint page) {
    char buf[128];
    buf[0] = 0;
    const size_t n = lpr_canvas_page_label(bridge(h)->canvas, page, buf, sizeof buf);
    return env->NewStringUTF(n > 0 ? buf : "");
}

// [width, height, pixels...] with ARGB pixels; empty on failure.
// Renders page 0 of an fd with a private engine context: the platform PdfRenderer aborts the process on
// pages whose Flate streams expand past its budget (GECE planos), while our engine renders them safely.
JNIEXPORT jintArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCoverThumbnail(JNIEnv* env, jclass,
                                                                                       jint fd, jint maxWidth) {
    jintArray empty = env->NewIntArray(0);
    if (fd < 0 || maxWidth <= 0) return empty;
    lp_context_options co;
    lp_context_options_init(&co);
#ifdef __ANDROID__
    co.font_dir = "/system/fonts";
#endif
    co.cache_budget = size_t(64) << 20;
    lp_context* ctx = nullptr;
    if (lp_context_create(&co, &ctx) != LP_OK || !ctx) return empty;
    lp_document* doc = nullptr;
    if (lp_document_open_fd(ctx, fd, nullptr, &doc) != LP_OK || !doc) {
        lp_context_destroy(ctx);
        return empty;
    }
    lp_page_box box;
    lp_page_box_init(&box);
    const bool validBox = lp_document_page_box(doc, 0, &box) == LP_OK && box.x1 > box.x0 && box.y1 > box.y0 &&
                          box.x1 - box.x0 < 1e6 && box.y1 - box.y0 < 1e6;
    const int w = std::clamp(int(maxWidth), 8, 512);
    const int h = validBox ? lp_fit_height(&box, w) : 0;
    if (validBox && h > 0 && h <= 2048) {
        lp_load_options lo;
        lp_load_options_init(&lo);
        lo.annotations = LP_ANNOTS_NONE;
        lo.text = 0;
        lp_page* page = nullptr;
        if (lp_page_load(doc, 0, &lo, &page) == LP_OK && page) {
            std::vector<uint32_t> px(size_t(w) * size_t(h));
            lp_render_params rp;
            lp_render_params_init(&rp);
            lp_fit_matrix(&box, w, 1.0, rp.matrix);
            rp.background = 0xFFFFFFFFu;
            rp.threads = 1;
            lp_bitmap bm{px.data(), w, h, size_t(w) * 4, LP_PIXEL_NATIVE};
            if (lp_page_render(page, &rp, &bm) == LP_OK) {
                std::vector<jint> out(px.size() + 2);
                out[0] = w;
                out[1] = h;
                for (size_t i = 0; i < px.size(); ++i) {
                    const uint32_t v = px[i];
                    const uint32_t r = v & 0xFFu, g = (v >> 8) & 0xFFu, b = (v >> 16) & 0xFFu, a = (v >> 24) & 0xFFu;
                    out[2 + i] = jint((a << 24) | (r << 16) | (g << 8) | b);
                }
                jintArray arr = env->NewIntArray(jsize(out.size()));
                if (arr) {
                    env->SetIntArrayRegion(arr, 0, jsize(out.size()), out.data());
                    empty = arr;
                }
            }
            lp_page_close(page);
        }
    }
    lp_document_close(doc);
    lp_context_destroy(ctx);
    return empty;
}

JNIEXPORT jintArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeThumbnail(JNIEnv* env, jobject, jlong h,
                                                                                   jint page, jint maxWidth) {
    int w = 0, hh = 0;
    lpr_canvas_page_thumbnail(bridge(h)->canvas, page, maxWidth, &w, &hh, nullptr);
    if (w <= 0 || hh <= 0) return env->NewIntArray(0);
    std::vector<uint32_t> px(size_t(w) * size_t(hh));
    if (lpr_canvas_page_thumbnail(bridge(h)->canvas, page, maxWidth, &w, &hh, px.data()) != LPR_OK)
        return env->NewIntArray(0);
    std::vector<jint> out(px.size() + 2);
    out[0] = w;
    out[1] = hh;
    for (size_t i = 0; i < px.size(); ++i) {
        // Native RGBA bytes (Android): r, g, b, a in memory; ARGB int for Bitmap.
        const uint32_t v = px[i];
        const uint32_t r = v & 0xFFu, g = (v >> 8) & 0xFFu, b = (v >> 16) & 0xFFu, a = (v >> 24) & 0xFFu;
        out[2 + i] = jint((a << 24) | (r << 16) | (g << 8) | b);
    }
    jintArray arr = env->NewIntArray(jsize(out.size()));
    if (arr) env->SetIntArrayRegion(arr, 0, jsize(out.size()), out.data());
    return arr;
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeStats(JNIEnv* env, jobject, jlong h,
                                                                          jfloatArray out) {
    lpr_canvas_stats s;
    lpr_canvas_stats_init(&s);
    lpr_canvas_get_stats(bridge(h)->canvas, &s);
    const jfloat v[] = {s.frame_ms_last,
                        s.frame_ms_p95,
                        s.interval_ms_p95,
                        float(s.frames),
                        float(s.janky_frames),
                        float(s.tiles_cached),
                        float(double(s.cache_bytes) / (1024.0 * 1024.0)),
                        float(s.tiles_queued),
                        float(s.tiles_rendering),
                        float(s.tiles_rendered),
                        s.render_ms_avg,
                        s.upload_ms_last,
                        float(s.pages_loaded),
                        s.zoom,
                        float(s.first_visible_page),
                        float(s.level),
                        float(s.presents),
                        float(s.full_refreshes),
                        s.settle_ms_last,
                        float(s.pages_indexed),
                        float(s.load_percent),
                        float(s.tiles_from_disk)};
    const jsize n = jsize(sizeof v / sizeof v[0]);
    if (env->GetArrayLength(out) >= n) env->SetFloatArrayRegion(out, 0, n, v);
}

}  // extern "C"
