// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.os.Handler
import android.os.Looper

/**
 * The shared canvas (C++). Created and destroyed on the main thread; frames come from the render thread of
 * [CanvasView]. Events arrive on the main thread, inside the calls that cause them.
 */
/** cacheBytes: GPU memory for tiles; pageCacheBytes: memory for cached pages (0 = the canvas default);
 *  diskCacheDir: folder for tiles kept between runs (null = none); diskCacheLimit: bytes (0 = 256 MiB). */
class NativeCanvas(
    density: Float,
    cacheBytes: Long = 0,
    pageCacheBytes: Long = 0,
    diskCacheDir: String? = null,
    diskCacheLimit: Long = 0,
    tileSize: Int = 0,
) {
    private var handle: Long = nativeCreate(density, cacheBytes, pageCacheBytes, diskCacheDir, diskCacheLimit, tileSize)
    private val life = Any()
    private val trimmer = java.util.concurrent.Executors.newSingleThreadExecutor()

    /** Set by the view: asks it for a frame. Called on the main thread. */
    var onFrameRequested: (() -> Unit)? = null

    /** A centre tap on a paged screen: show or hide the reading menu. */
    var onMenu: (() -> Unit)? = null

    /** The page read changed (0-based), by input or a command. */
    var onPage: ((Int) -> Unit)? = null

    /** A search match arrived (called on the main thread). */
    var onMatch: ((page: Int, matchIndex: Int, matchCount: Int, snippet: String, offset: Int, length: Int) -> Unit)? = null
    private val mainHandler = Handler(Looper.getMainLooper())

    /** Opens the document; password null when the file is not encrypted. */
    fun open(fd: Int, password: String? = null): Int = nativeOpenFd(handle, fd, password)
    val pageCount: Int get() = nativePageCount(handle)

    // Render thread.
    fun gpuAttach(contextLost: Boolean): Int = nativeGpuAttach(handle, contextLost)
    fun gpuDetach(contextLost: Boolean) = nativeGpuDetach(handle, contextLost)
    fun resize(width: Int, height: Int) = nativeResize(handle, width, height)

    /** Returns [DRAW_AGAIN] and [DRAW_PRESENT] bits; the update kind with [updateOf]. */
    fun draw(frameTimeNs: Long): Int = nativeDraw(handle, frameTimeNs)

    // Main thread.
    fun touch(count: Int, ids: IntArray, xy: FloatArray, timeNs: Long, cancelled: Boolean) =
        nativeTouch(handle, count, ids, xy, timeNs, cancelled)

    fun setPaged(paged: Boolean) = nativeSetPaged(handle, paged)
    fun setTapTurns(on: Boolean) = nativeSetTapTurns(handle, on)

    /** Continuous: a centre tap sends [onMenu] (paged screens and e-paper open the menu anyway). */
    fun setTapMenu(on: Boolean) = nativeSetTapMenu(handle, on)

    /** Paged: two pages side by side (the cover alone, then pairs); ignored in continuous mode. */
    fun setSpread(on: Boolean) = nativeSetSpread(handle, on)
    fun turn(delta: Int) = nativeTurn(handle, delta)
    fun goToPage(page: Int) = nativeGoToPage(handle, page)

    /** A point of a page (y from its top, 0..1 of its height) at the top of the screen; paged, the page. */
    fun goTo(page: Int, y: Float) = nativeGoTo(handle, page, y)

    /** The open document's outline (empty when it has none). Off the main thread: it waits for a frame. */
    fun outline(): Outline = synchronized(life) {
        val o = if (handle != 0L) nativeOutline(handle) else 0L
        if (o == 0L) return Outline.EMPTY
        try {
            val titles = nativeOutlineStrings(o, false)
            val labels = nativeOutlineStrings(o, true)
            val ints = nativeOutlineInts(o)
            val ys = nativeOutlineYs(o)
            val items = titles.indices.map { i ->
                OutlineItem(
                    title = String(titles[i], Charsets.UTF_8),
                    label = String(labels[i], Charsets.UTF_8),
                    depth = ints[i * 5],
                    parent = ints[i * 5 + 1],
                    childCount = ints[i * 5 + 2],
                    open = ints[i * 5 + 3] != 0,
                    page = ints[i * 5 + 4],
                    y = ys[i],
                )
            }
            Outline(o, items)
        } catch (e: Throwable) {
            nativeOutlineClose(o)
            throw e
        }
    }

    /** The item of the section being read, or -1. Off the main thread: it waits for a frame. */
    fun currentSection(outline: Outline): Int = synchronized(life) {
        synchronized(outline) { if (handle == 0L || outline.handle == 0L) -1 else nativeOutlineCurrent(handle, outline.handle) }
    }
    val currentPage: Int get() = nativeCurrentPage(handle)
    fun fit() = nativeFit(handle)
    fun zoomBy(factor: Float) = nativeZoomBy(handle, factor)
    fun setDisplay(
        epaper: Boolean,
        fullRefreshEvery: Int,
        flash: Boolean,
        textDarkness: Float,
        saturation: Float,
        previewMs: Int = 0,
        invert: Boolean = false,
    ) = nativeSetDisplay(handle, epaper, fullRefreshEvery, flash, textDarkness, saturation, previewMs, invert)
    fun refresh(full: Boolean) = nativeRefresh(handle, full)

    fun stats(out: FloatArray) = nativeStats(handle, out)

    /** Starts a search of pages first..last on a worker thread; matches arrive through [onMatch]. */
    fun search(query: String, flags: Int, first: Int, last: Int): Int =
        if (handle != 0L) nativeSearchStart(handle, query, flags, first, last) else -1

    /** Stops the search in progress, if any. */
    fun cancelSearch() {
        if (handle != 0L) nativeSearchCancel(handle)
    }

    /** Quads of the match at matchIndex (character index in the page text), normalised to the page. */
    fun matchQuads(page: Int, query: String, flags: Int, matchIndex: Int): FloatArray =
        if (handle != 0L) nativeMatchQuads(handle, page, query, flags, matchIndex) else FloatArray(0)

    /** Sets the highlight quads (normalised, 8 floats each); an empty array clears it. */
    fun setHighlight(page: Int, quads: FloatArray) {
        if (handle != 0L) nativeSetHighlight(handle, page, if (quads.isEmpty()) null else quads)
    }

    /** Identity of the open document's bytes (64 hex digits); "" when none. Off the main thread. */
    fun fingerprint(): String = if (handle != 0L) nativeFingerprint(handle) else ""

    /** The view: [page, x, y, zoom]. */
    fun viewPos(): FloatArray = if (handle != 0L) nativeViewPos(handle) else FloatArray(4)

    fun setPos(page: Int, x: Float, y: Float, zoom: Float) {
        if (handle != 0L) nativeSetPos(handle, page, x, y, zoom)
    }

    /** The page's label ("iv", "A-3"), or "" when the document defines none. */
    fun pageLabel(page: Int): String = if (handle != 0L) nativePageLabel(handle, page) else ""

    /** [width, height, ARGB pixels...] of the page rendered maxWidth px wide; empty on failure. */
    fun thumbnail(page: Int, maxWidth: Int): IntArray =
        if (handle != 0L) nativeThumbnail(handle, page, maxWidth) else IntArray(0)

    /** Memory pressure (1 moderate or in the background, 2 critical): frees what the screen does not show. */
    fun trim(level: Int) {
        if (trimmer.isShutdown) return
        trimmer.execute {
            // May wait for a tile render: never on the UI thread. The lock keeps the canvas alive meanwhile.
            synchronized(life) { if (handle != 0L) nativeTrim(handle, level) }
        }
    }

    /** After the render thread has stopped. */
    fun release() {
        synchronized(life) {
            if (handle != 0L) nativeDestroy(handle)
            handle = 0L
        }
        trimmer.shutdown()
    }

    @Suppress("unused") // called from native code
    private fun requestFrame() {
        onFrameRequested?.invoke()
    }

    @Suppress("unused") // called from native code
    private fun onEvent(kind: Int, value: Int) {
        when (kind) {
            EVENT_MENU -> onMenu?.invoke()
            EVENT_PAGE -> onPage?.invoke(value)
        }
    }

    /** Called from the native search thread: only posts to the main thread. Returns 0 to keep searching. */
    @Suppress("unused") // called from native code
    private fun onSearchResult(page: Int, matchIndex: Int, matchCount: Int, snippet: String, offset: Int, length: Int): Int {
        mainHandler.post {
            onMatch?.invoke(page, matchIndex, matchCount, snippet, offset, length)
        }
        return 0
    }

    private external fun nativeCreate(
        density: Float,
        cacheBytes: Long,
        pageCacheBytes: Long,
        diskCacheDir: String?,
        diskCacheLimit: Long,
        tileSize: Int,
    ): Long
    private external fun nativeDestroy(handle: Long)
    private external fun nativeOpenFd(handle: Long, fd: Int, password: String?): Int
    private external fun nativePageCount(handle: Long): Int
    private external fun nativeGpuAttach(handle: Long, contextLost: Boolean): Int
    private external fun nativeGpuDetach(handle: Long, contextLost: Boolean)
    private external fun nativeResize(handle: Long, width: Int, height: Int)
    private external fun nativeDraw(handle: Long, frameTimeNs: Long): Int
    private external fun nativeTouch(handle: Long, count: Int, ids: IntArray, xy: FloatArray, timeNs: Long, cancelled: Boolean)
    private external fun nativeSetPaged(handle: Long, paged: Boolean)
    private external fun nativeSetTapTurns(handle: Long, on: Boolean)
    private external fun nativeSetTapMenu(handle: Long, on: Boolean)
    private external fun nativeSetSpread(handle: Long, on: Boolean)
    private external fun nativeTurn(handle: Long, delta: Int)
    private external fun nativeGoToPage(handle: Long, page: Int)
    private external fun nativeCurrentPage(handle: Long): Int
    private external fun nativeFit(handle: Long)
    private external fun nativeTrim(handle: Long, level: Int)
    private external fun nativeZoomBy(handle: Long, factor: Float)
    private external fun nativeSetDisplay(handle: Long, epaper: Boolean, fullEvery: Int, flash: Boolean, darkness: Float, saturation: Float, previewMs: Int, invert: Boolean)
    private external fun nativeRefresh(handle: Long, full: Boolean)
    private external fun nativeStats(handle: Long, out: FloatArray)
    private external fun nativeGoTo(handle: Long, page: Int, y: Float)
    private external fun nativeOutline(handle: Long): Long
    private external fun nativeOutlineCurrent(handle: Long, outline: Long): Int
    private external fun nativeSearchStart(handle: Long, query: String, flags: Int, first: Int, last: Int): Int
    private external fun nativeSearchCancel(handle: Long)
    private external fun nativeMatchQuads(handle: Long, page: Int, query: String, flags: Int, matchIndex: Int): FloatArray
    private external fun nativeSetHighlight(handle: Long, page: Int, quads: FloatArray?)
    private external fun nativeFingerprint(handle: Long): String
    private external fun nativeViewPos(handle: Long): FloatArray
    private external fun nativeSetPos(handle: Long, page: Int, x: Float, y: Float, zoom: Float)
    private external fun nativePageLabel(handle: Long, page: Int): String
    private external fun nativeThumbnail(handle: Long, page: Int, maxWidth: Int): IntArray

    companion object {
        const val STATUS_OK = 0
        const val STATUS_PASSWORD = 4
        const val STATUS_MEMORY = 5
        const val STATS_SIZE = 22

        const val DRAW_AGAIN = 1
        const val DRAW_PRESENT = 2
        const val UPDATE_NORMAL = 0
        const val UPDATE_FAST = 1
        const val UPDATE_QUALITY = 2
        const val UPDATE_FULL = 3

        fun updateOf(drawResult: Int): Int = (drawResult shr 2) and 3

        private const val EVENT_MENU = 1
        private const val EVENT_PAGE = 2

        @JvmStatic private external fun nativeOutlineClose(outline: Long)
        @JvmStatic private external fun nativeOutlineStrings(outline: Long, labels: Boolean): Array<ByteArray>
        @JvmStatic private external fun nativeOutlineInts(outline: Long): IntArray
        @JvmStatic private external fun nativeOutlineYs(outline: Long): FloatArray

        /** [width, height, ARGB pixels...] of page 0 rendered maxWidth px wide with a private engine
         *  context; empty on failure. Off the main thread. */
        fun coverThumbnail(fd: Int, maxWidth: Int): IntArray = nativeCoverThumbnail(fd, maxWidth)
        @JvmStatic private external fun nativeCoverThumbnail(fd: Int, maxWidth: Int): IntArray

        internal fun closeOutline(outline: Long) = nativeOutlineClose(outline)

        /** Loads the native library (done by the first use of this class). */
        fun ensureLoaded() = Unit

        init {
            System.loadLibrary("lpr_jni")
        }
    }
}

/** One section of a document's outline, in pre-order: children follow their parent. */
class OutlineItem(
    val title: String,
    val label: String, // the target page's label or number; "" when the item leads nowhere
    val depth: Int,
    val parent: Int,
    val childCount: Int,
    val open: Boolean, // expanded by default
    val page: Int, // 0-based; -1 when the item leads nowhere in this document
    val y: Float, // target below the top of the page, 0..1 of its height
)

/** A copy of a document's outline; [close] frees the native part, which tracks the section being read. */
class Outline internal constructor(handle: Long, val items: List<OutlineItem>) : AutoCloseable {
    internal var handle: Long = handle
        private set

    override fun close() {
        synchronized(this) {
            if (handle != 0L) NativeCanvas.closeOutline(handle)
            handle = 0L
        }
    }

    companion object {
        val EMPTY = Outline(0L, emptyList())
    }
}
