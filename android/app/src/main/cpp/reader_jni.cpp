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
#include <laminapdf_reader/canvas.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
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
};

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

// The substitute fonts' folder, set once at start, before any core is made.
static std::string gFontDir;

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetFontDir(JNIEnv* env, jclass, jstring dir) {
    const char* d = env->GetStringUTFChars(dir, nullptr);
    gFontDir = d ? d : "";
    if (d) env->ReleaseStringUTFChars(dir, d);
}

JNIEXPORT jlong JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCreate(JNIEnv* env, jobject self, jfloat density,
                                                                            jlong cacheBytes, jstring cacheDir) {
    auto* b = new Bridge;
    env->GetJavaVM(&b->vm);
    b->listener = env->NewGlobalRef(self);
    b->requestFrame = env->GetMethodID(env->GetObjectClass(self), "requestFrame", "()V");
    b->onEvent = env->GetMethodID(env->GetObjectClass(self), "onEvent", "(II)V");
    if (pipe2(b->pipe, O_NONBLOCK | O_CLOEXEC) != 0) b->pipe[0] = b->pipe[1] = -1;
    b->looper = ALooper_forThread();
    if (b->looper && b->pipe[0] >= 0) {
        ALooper_acquire(b->looper);
        ALooper_addFd(b->looper, b->pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, onPipe, b);
    }
    // Page images kept between runs, in the app's cache folder (the system may clear it).
    const char* dir = cacheDir ? env->GetStringUTFChars(cacheDir, nullptr) : nullptr;
    lpr_core_options co;
    lpr_core_options_init(&co);
    co.cache_dir = dir;
    co.cache_limit = uint64_t(512) << 20;
    co.font_dir = gFontDir.c_str();
    lpr_core_create_with(&co, &b->core);
    if (dir) env->ReleaseStringUTFChars(cacheDir, dir);
    lpr_canvas_options o;
    lpr_canvas_options_init(&o);
    o.density = density;
    o.cache_bytes = cacheBytes;
    o.wake = wake;
    o.wake_user = b;
    o.event = event;
    o.event_user = b;
    lpr_canvas_create(b->core, &o, &b->canvas);
    return reinterpret_cast<jlong>(b);
}

// After the GL thread has stopped.
JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeDestroy(JNIEnv* env, jobject, jlong h) {
    Bridge* b = bridge(h);
    lpr_canvas_gpu_detach(b->canvas, 1);
    lpr_canvas_destroy(b->canvas);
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

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetLayout(JNIEnv*, jobject, jlong h,
                                                                              jboolean horizontal, jint spreads,
                                                                              jboolean rightToLeft) {
    lpr_canvas_layout l;
    lpr_canvas_layout_init(&l);
    l.horizontal = horizontal ? 1 : 0;
    l.spreads = spreads != 0 ? 1 : 0;
    l.cover_alone = spreads == 2 ? 1 : 0;
    l.right_to_left = rightToLeft ? 1 : 0;
    lpr_canvas_set_layout(bridge(h)->canvas, &l);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetTapTurns(JNIEnv*, jobject, jlong h,
                                                                                jboolean on) {
    lpr_canvas_set_tap_turns(bridge(h)->canvas, on ? 1 : 0);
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

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeZoomAt(JNIEnv*, jobject, jlong h, jfloat f,
                                                                           jfloat x, jfloat y) {
    lpr_canvas_zoom_at(bridge(h)->canvas, f, x, y);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeScroll(JNIEnv*, jobject, jlong h, jfloat dx,
                                                                           jfloat dy) {
    lpr_canvas_scroll(bridge(h)->canvas, dx, dy);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeFit(JNIEnv*, jobject, jlong h) {
    lpr_canvas_fit(bridge(h)->canvas);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetDisplay(
    JNIEnv*, jobject, jlong h, jboolean epaper, jint fullEvery, jboolean flash, jfloat darkness, jfloat saturation,
    jint previewMs, jint background, jboolean night, jint paper, jboolean colorPanel) {
    lpr_canvas_display d;
    lpr_canvas_display_init(&d);
    d.epaper = epaper ? 1 : 0;
    d.full_refresh_every = fullEvery;
    d.full_refresh_flash = flash ? 1 : 0;
    d.text_darkness = darkness;
    d.saturation = saturation;
    d.preview_interval_ms = previewMs;
    d.background = uint32_t(background);
    d.night = night ? 1 : 0;
    d.paper = uint32_t(paper);
    d.color_panel = colorPanel ? 1 : 0;
    lpr_canvas_set_display(bridge(h)->canvas, &d);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetTool(JNIEnv*, jobject, jlong h, jint tool,
                                                                            jint color, jfloat width, jfloat opacity) {
    lpr_ink_style s;
    lpr_ink_style_init(&s, lpr_tool(tool));
    s.color = uint32_t(color) & 0xFFFFFFu;
    if (width > 0) s.width = width;
    if (opacity > 0) s.opacity = opacity;
    lpr_canvas_set_tool(bridge(h)->canvas, lpr_tool(tool), &s);
}

JNIEXPORT jboolean JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeStylus(JNIEnv*, jobject, jlong h, jint phase,
                                                                               jfloat x, jfloat y, jfloat pressure,
                                                                               jboolean eraser, jlong timeNs) {
    return lpr_canvas_stylus(bridge(h)->canvas, lpr_stylus_phase(phase), x, y, pressure, eraser ? 1 : 0, timeNs)
               ? JNI_TRUE
               : JNI_FALSE;
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeEditState(JNIEnv*, jobject, jlong h) {
    return jint(lpr_canvas_edit_state(bridge(h)->canvas));
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeUndo(JNIEnv*, jobject, jlong h) {
    lpr_canvas_undo(bridge(h)->canvas);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeRedo(JNIEnv*, jobject, jlong h) {
    lpr_canvas_redo(bridge(h)->canvas);
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSaveFd(JNIEnv*, jobject, jlong h, jint fd,
                                                                           jboolean append) {
    return jint(lpr_canvas_save_fd(bridge(h)->canvas, fd, append ? 1 : 0));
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

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeReadingPoint(JNIEnv* env, jobject, jlong h,
                                                                                 jfloatArray out) {
    float y = 0;
    const int page = lpr_canvas_reading_point(bridge(h)->canvas, &y);
    env->SetFloatArrayRegion(out, 0, 1, &y);
    return page;
}

JNIEXPORT jstring JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeFingerprint(JNIEnv* env, jobject, jlong h) {
    char id[65];
    return lpr_canvas_fingerprint(bridge(h)->canvas, id) ? env->NewStringUTF(id) : nullptr;
}

// How the file asks to be shown: null with no document, else its title ("" when none); out = right to left,
// spreads (-1 when the file says nothing), show the title.
JNIEXPORT jstring JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeDocumentPrefs(JNIEnv* env, jobject, jlong h,
                                                                                     jintArray out) {
    lpr_document_prefs p;
    lpr_document_prefs_init(&p);
    if (!lpr_canvas_document_prefs(bridge(h)->canvas, &p)) return nullptr;
    const jint v[3] = {p.right_to_left, p.spreads, p.show_title};
    env->SetIntArrayRegion(out, 0, 3, v);
    return env->NewStringUTF(p.title);
}

// Library pictures: a core of their own, one drawing at a time. Pixels R, G, B, A premultiplied, the byte order
// of an ARGB_8888 bitmap.
JNIEXPORT jbyteArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeThumbnail(JNIEnv* env, jclass, jint fd,
                                                                                    jint width, jintArray size) {
    static std::mutex mutex;
    static lpr_core* core = nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    if (!core) {
        lpr_core_options co;
        lpr_core_options_init(&co);
        co.font_dir = gFontDir.c_str();
        if (lpr_core_create_with(&co, &core) != LPR_OK) return nullptr;
    }
    lpr_thumbnail* t = nullptr;
    if (lpr_thumbnail_fd(core, fd, nullptr, width, &t) != LPR_OK || !t) return nullptr;
    const jint wh[2] = {lpr_thumbnail_width(t), lpr_thumbnail_height(t)};
    const jsize bytes = wh[0] * wh[1] * 4;
    jbyteArray out = bytes > 0 ? env->NewByteArray(bytes) : nullptr;
    if (out) {
        env->SetByteArrayRegion(out, 0, bytes, static_cast<const jbyte*>(lpr_thumbnail_pixels(t)));
        env->SetIntArrayRegion(size, 0, 2, wh);
    }
    lpr_thumbnail_close(t);
    return out;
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
                        s.load_percent};
    const jsize n = jsize(sizeof v / sizeof v[0]);
    if (env->GetArrayLength(out) >= n) env->SetFloatArrayRegion(out, 0, n, v);
}

namespace {

jbyteArray bytes(JNIEnv* env, const char* data, size_t n) {
    jbyteArray out = env->NewByteArray(jsize(n));
    if (out) env->SetByteArrayRegion(out, 0, jsize(n), reinterpret_cast<const jbyte*>(data));
    return out;
}

}  // namespace

// The address of the last tapped link as UTF-8, or null.
JNIEXPORT jbyteArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeTakeLink(JNIEnv* env, jobject, jlong h) {
    const size_t need = lpr_canvas_take_link(bridge(h)->canvas, nullptr, 0);
    if (need == 0) return nullptr;
    std::string uri(need + 1, '\0');
    lpr_canvas_take_link(bridge(h)->canvas, uri.data(), uri.size());
    uri.resize(std::strlen(uri.c_str()));
    return bytes(env, uri.data(), uri.size());
}

JNIEXPORT jboolean JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSelectAt(JNIEnv*, jobject, jlong h, jfloat x,
                                                                                 jfloat y) {
    return lpr_canvas_select_at(bridge(h)->canvas, x, y) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSelectClear(JNIEnv*, jobject, jlong h) {
    lpr_canvas_select_clear(bridge(h)->canvas);
}

// active, page, dragging, x0, y0, x1, y1
JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSelection(JNIEnv* env, jobject, jlong h,
                                                                              jfloatArray out) {
    lpr_selection s;
    lpr_selection_init(&s);
    lpr_canvas_selection(bridge(h)->canvas, &s);
    const jfloat v[7] = {float(s.active), float(s.page), float(s.dragging), s.x0, s.y0, s.x1, s.y1};
    env->SetFloatArrayRegion(out, 0, 7, v);
}

JNIEXPORT jbyteArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSelectionText(JNIEnv* env, jobject, jlong h) {
    const size_t need = lpr_canvas_selection_text(bridge(h)->canvas, nullptr, 0);
    if (need == 0) return nullptr;
    std::string text(need + 1, '\0');
    lpr_canvas_selection_text(bridge(h)->canvas, text.data(), text.size());
    text.resize(std::strlen(text.c_str()));
    return bytes(env, text.data(), text.size());
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCommentsLoad(JNIEnv*, jobject, jlong h) {
    lpr_canvas_comments_load(bridge(h)->canvas);
}

// active, done, count, pages scanned
JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCommentsState(JNIEnv* env, jobject, jlong h,
                                                                                  jintArray out) {
    lpr_comments_state s;
    lpr_comments_state_init(&s);
    lpr_canvas_comments_state(bridge(h)->canvas, &s);
    const jint v[4] = {s.active, s.done, s.count, s.pages_scanned};
    env->SetIntArrayRegion(out, 0, 4, v);
}

// A comment as fields separated by NUL: type, author, subject, date, state, text, then per reply author, date,
// text. ints: page, replies, has colour, colour. Null when it does not exist.
JNIEXPORT jbyteArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeComment(JNIEnv* env, jobject, jlong h,
                                                                                  jint index, jintArray ints) {
    lpr_canvas* canvas = bridge(h)->canvas;
    lpr_comment c;
    lpr_comment_init(&c);
    if (!lpr_canvas_comment(canvas, index, &c)) return nullptr;
    const jint v[4] = {c.page, c.replies, c.has_color, jint(c.color)};
    env->SetIntArrayRegion(ints, 0, 4, v);
    std::string out;
    auto field = [&out](const char* s) {
        out += s;
        out += '\0';
    };
    auto text = [&](int reply) {
        std::string t(lpr_canvas_comment_text(canvas, index, reply, nullptr, 0) + 1, '\0');
        lpr_canvas_comment_text(canvas, index, reply, t.data(), t.size());
        field(t.c_str());
    };
    field(c.type);
    field(c.author);
    field(c.subject);
    field(c.date);
    field(c.state);
    text(-1);
    for (int i = 0; i < c.replies; ++i) {
        lpr_comment_reply r;
        lpr_comment_reply_init(&r);
        lpr_canvas_comment_reply(canvas, index, i, &r);
        field(r.author);
        field(r.date);
        text(i);
    }
    return bytes(env, out.data(), out.size());
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCommentShow(JNIEnv*, jobject, jlong h, jint index) {
    lpr_canvas_comment_show(bridge(h)->canvas, index);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeCommentUnmark(JNIEnv*, jobject, jlong h) {
    lpr_canvas_comment_unmark(bridge(h)->canvas);
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeLayerRows(JNIEnv*, jobject, jlong h) {
    return lpr_canvas_layer_rows(bridge(h)->canvas);
}

// out: layer, depth, visible, locked; returns the name, or null when the row does not exist.
JNIEXPORT jbyteArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeLayerRow(JNIEnv* env, jobject, jlong h,
                                                                                   jint row, jintArray out) {
    lpr_layer_row r;
    lpr_layer_row_init(&r);
    if (!lpr_canvas_layer_row(bridge(h)->canvas, row, &r)) return nullptr;
    const jint v[4] = {r.layer, r.depth, r.visible, r.locked};
    env->SetIntArrayRegion(out, 0, 4, v);
    return bytes(env, r.name, std::strlen(r.name));
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSetLayer(JNIEnv*, jobject, jlong h, jint layer,
                                                                             jboolean visible) {
    lpr_canvas_set_layer_visible(bridge(h)->canvas, layer, visible ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeResetLayers(JNIEnv*, jobject, jlong h) {
    lpr_canvas_reset_layers(bridge(h)->canvas);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSearch(JNIEnv* env, jobject, jlong h,
                                                                           jbyteArray query, jboolean matchCase,
                                                                           jboolean wholeWords, jboolean accents) {
    const jsize n = env->GetArrayLength(query);
    std::string q(size_t(n), '\0');
    env->GetByteArrayRegion(query, 0, n, reinterpret_cast<jbyte*>(q.data()));
    lpr_search_options o;
    lpr_search_options_init(&o);
    o.match_case = matchCase ? 1 : 0;
    o.whole_word = wholeWords ? 1 : 0;
    o.match_diacritics = accents ? 0 : 1;
    lpr_canvas_search(bridge(h)->canvas, q.c_str(), &o);
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSearchClear(JNIEnv*, jobject, jlong h) {
    lpr_canvas_search_clear(bridge(h)->canvas);
}

// active, done, count, pages searched, current.
JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSearchState(JNIEnv* env, jobject, jlong h,
                                                                                jintArray out) {
    lpr_search_state s;
    lpr_search_state_init(&s);
    lpr_canvas_search_state(bridge(h)->canvas, &s);
    const jint v[] = {s.active, s.done, s.count, s.pages_searched, s.current};
    if (env->GetArrayLength(out) >= 5) env->SetIntArrayRegion(out, 0, 5, v);
}

// The snippet of a match as UTF-8 (null when there is no such match); page, match offset and length in bytes.
JNIEXPORT jbyteArray JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSearchGet(JNIEnv* env, jobject, jlong h,
                                                                                    jint index, jintArray out) {
    lpr_search_match m;
    lpr_search_match_init(&m);
    if (lpr_canvas_search_get(bridge(h)->canvas, index, &m) != LPR_OK) return nullptr;
    const jint v[] = {m.page, m.match_offset, m.match_length};
    if (env->GetArrayLength(out) >= 3) env->SetIntArrayRegion(out, 0, 3, v);
    return bytes(env, m.snippet, std::strlen(m.snippet));
}

JNIEXPORT void JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSearchShow(JNIEnv*, jobject, jlong h, jint index) {
    lpr_canvas_search_show(bridge(h)->canvas, index);
}

JNIEXPORT jint JNICALL Java_com_laminapdf_reader_NativeCanvas_nativeSearchStep(JNIEnv*, jobject, jlong h,
                                                                               jint direction) {
    return lpr_canvas_search_step(bridge(h)->canvas, direction);
}

}  // extern "C"
