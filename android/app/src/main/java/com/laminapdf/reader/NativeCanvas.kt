// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.graphics.RectF

/**
 * The shared canvas (C++). Created and destroyed on the main thread; frames come from the render thread of
 * [CanvasView]. Events arrive on the main thread, inside the calls that cause them.
 */
/** cacheBytes: GPU memory for tiles (0 = the canvas default); cacheDir: where page images are kept between runs. */
class NativeCanvas(density: Float, cacheBytes: Long = 0, cacheDir: String? = null) {
    private var handle: Long = nativeCreate(density, cacheBytes, cacheDir)
    private val life = Any()
    private val trimmer = java.util.concurrent.Executors.newSingleThreadExecutor()

    /** Set by the view: asks it for a frame. Called on the main thread. */
    var onFrameRequested: (() -> Unit)? = null

    /** A centre tap on a paged screen: show or hide the reading menu. */
    var onMenu: (() -> Unit)? = null

    /** The page read changed (0-based), by input or a command. */
    var onPage: ((Int) -> Unit)? = null

    /** A link to a web address or e-mail was tapped: take it with [takeLink]. */
    var onLink: (() -> Unit)? = null

    /** A comment on a page was tapped (UI thread): read it with `comment(TAPPED_COMMENT)`. */
    var onComment: (() -> Unit)? = null

    /** The text selection appeared, changed or went (UI thread): read it with [selection]. */
    var onSelection: (() -> Unit)? = null

    /** Ink was added, removed, undone, redone or saved (UI thread); error is an EDIT_ERROR_* or 0. */
    var onEdit: ((error: Int) -> Unit)? = null

    // ---- ink

    /** tool: TOOL_*; colour 0xRRGGBB, width in points at zoom 1, opacity 0..1. */
    fun setTool(tool: Int, color: Int, width: Float, opacity: Float) = nativeSetTool(handle, tool, color, width, opacity)

    /** One stylus sample (STYLUS_* phase). pressure < 0: none. False: no tool, send it on as a touch. */
    fun stylus(phase: Int, x: Float, y: Float, pressure: Float, eraser: Boolean, timeNs: Long): Boolean =
        nativeStylus(handle, phase, x, y, pressure, eraser, timeNs)

    /** EDIT_* bits. */
    val editState: Int get() = nativeEditState(handle)
    fun undo() = nativeUndo(handle)
    fun redo() = nativeRedo(handle)

    /** Appends the edits to the file the document came from: fd open for reading and writing. 0 on success. */
    fun saveAppend(fd: Int): Int = nativeSaveFd(handle, fd, true)

    /** Writes the whole document with its edits to another file (fd open for writing, empty). 0 on success. */
    fun saveCopy(fd: Int): Int = nativeSaveFd(handle, fd, false)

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

    /** spreads: 0 one page, 1 two pages, 2 two pages with the cover alone. Keeps the page being read. */
    fun setLayout(horizontal: Boolean, spreads: Int, rightToLeft: Boolean) =
        nativeSetLayout(handle, horizontal, spreads, rightToLeft)
    fun setTapTurns(on: Boolean) = nativeSetTapTurns(handle, on)
    fun turn(delta: Int) = nativeTurn(handle, delta)
    fun goToPage(page: Int) = nativeGoToPage(handle, page)

    /** A point of a page (y from its top, 0..1 of its height) at the top of the screen; paged, the page. */
    fun goTo(page: Int, y: Float) = nativeGoTo(handle, page, y)

    /** The address of the last tapped link, once. */
    fun takeLink(): String? = synchronized(life) {
        if (handle == 0L) null else nativeTakeLink(handle)?.let { String(it, Charsets.UTF_8) }
    }

    /** A long press at a point of the view (pixels): selects the word there; the finger still down extends it. */
    fun selectAt(x: Float, y: Float): Boolean = synchronized(life) { handle != 0L && nativeSelectAt(handle, x, y) }

    fun clearSelection() = synchronized(life) { if (handle != 0L) nativeSelectClear(handle) }

    fun selection(): Selection = synchronized(life) {
        val v = FloatArray(7)
        if (handle != 0L) nativeSelection(handle, v)
        Selection(v[0] != 0f, v[1].toInt(), v[2] != 0f, RectF(v[3], v[4], v[5], v[6]))
    }

    fun selectedText(): String? = synchronized(life) {
        if (handle == 0L) null else nativeSelectionText(handle)?.let { String(it, Charsets.UTF_8) }
    }

    /** Starts collecting the document's comments (once per document); they come while it runs. */
    fun loadComments() = synchronized(life) { if (handle != 0L) nativeCommentsLoad(handle) }

    fun commentsState(): CommentsState = synchronized(life) {
        val v = IntArray(4)
        if (handle != 0L) nativeCommentsState(handle, v)
        CommentsState(v[0] != 0, v[1] != 0, v[2], v[3])
    }

    /** A comment of the list, or [TAPPED_COMMENT]: the last one tapped on a page. */
    fun comment(index: Int): Comment? = synchronized(life) {
        if (handle == 0L) return null
        val v = IntArray(4)
        val bytes = nativeComment(handle, index, v) ?: return null
        val f = String(bytes, Charsets.UTF_8).split('\u0000')
        val replies = (0 until v[1]).map { i ->
            Comment.Reply(f.getOrElse(6 + 3 * i) { "" }, f.getOrElse(7 + 3 * i) { "" }, f.getOrElse(8 + 3 * i) { "" })
        }
        Comment(index, v[0], f[0], f[1], f[2], f[3], f[4], f[5], if (v[2] != 0) v[3] else null, replies)
    }

    fun showComment(index: Int) = synchronized(life) { if (handle != 0L) nativeCommentShow(handle, index) }

    fun unmarkComment() = synchronized(life) { if (handle != 0L) nativeCommentUnmark(handle) }

    /** The document's layer panel; empty when it has no layers. */
    fun layerRows(): List<LayerRow> = synchronized(life) {
        if (handle == 0L) return emptyList()
        val v = IntArray(4)
        (0 until nativeLayerRows(handle)).mapNotNull { i ->
            nativeLayerRow(handle, i, v)?.let { LayerRow(i, v[0], v[1], v[2] != 0, v[3] != 0, String(it, Charsets.UTF_8)) }
        }
    }

    fun setLayer(layer: Int, visible: Boolean) = synchronized(life) { if (handle != 0L) nativeSetLayer(handle, layer, visible) }

    fun resetLayers() = synchronized(life) { if (handle != 0L) nativeResetLayers(handle) }

    /** Searches the document from the page being read; the matches come while it runs ([searchState]). */
    fun search(query: String, matchCase: Boolean, wholeWords: Boolean, ignoreAccents: Boolean) = synchronized(life) {
        if (handle != 0L) nativeSearch(handle, query.toByteArray(Charsets.UTF_8), matchCase, wholeWords, ignoreAccents)
    }

    fun clearSearch() = synchronized(life) { if (handle != 0L) nativeSearchClear(handle) }

    fun searchState(): SearchState = synchronized(life) {
        val v = IntArray(5)
        if (handle != 0L) nativeSearchState(handle, v)
        SearchState(v[0] != 0, v[1] != 0, v[2], v[3], if (handle != 0L) v[4] else -1)
    }

    fun searchMatch(index: Int): SearchMatch? = synchronized(life) {
        if (handle == 0L) return null
        val v = IntArray(3)
        val b = nativeSearchGet(handle, index, v) ?: return null
        val a = v[1].coerceIn(0, b.size)
        val e = (v[1] + v[2]).coerceIn(a, b.size)
        SearchMatch(
            index, v[0],
            String(b, 0, a, Charsets.UTF_8), String(b, a, e - a, Charsets.UTF_8), String(b, e, b.size - e, Charsets.UTF_8),
        )
    }

    fun showMatch(index: Int) = synchronized(life) { if (handle != 0L) nativeSearchShow(handle, index) }

    fun stepMatch(direction: Int): Int = synchronized(life) { if (handle != 0L) nativeSearchStep(handle, direction) else -1 }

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

    /** Where reading is: the page and the point of it at the top of the screen, for [goTo]. */
    fun readingPoint(): Pair<Int, Float> = synchronized(life) {
        val y = FloatArray(1)
        if (handle == 0L) 0 to 0f else nativeReadingPoint(handle, y) to y[0]
    }

    /** The identity of the open document's bytes (64 hexadecimal digits), or null. */
    fun fingerprint(): String? = synchronized(life) { if (handle == 0L) null else nativeFingerprint(handle) }

    /** How the open document asks to be shown; null with no document. */
    fun documentPrefs(): DocumentPrefs? = synchronized(life) {
        if (handle == 0L) return null
        val v = IntArray(3)
        val title = nativeDocumentPrefs(handle, v) ?: return null
        DocumentPrefs(v[0] != 0, v[1].takeIf { it >= 0 }, if (v[2] != 0) title.takeIf { it.isNotBlank() } else null)
    }
    fun fit() = nativeFit(handle)
    fun zoomBy(factor: Float) = nativeZoomBy(handle, factor)

    /** Zoom around a point of the view, in pixels (Ctrl with the wheel). */
    fun zoomAt(factor: Float, x: Float, y: Float) = nativeZoomAt(handle, factor, x, y)

    /** Moves the view by pixels, positive towards the right and the bottom of the document. */
    fun scroll(dx: Float, dy: Float) = nativeScroll(handle, dx, dy)
    fun setDisplay(
        epaper: Boolean,
        fullRefreshEvery: Int,
        flash: Boolean,
        textDarkness: Float,
        saturation: Float,
        previewMs: Int = 0,
        background: Int = 0,
        night: Boolean = false,
        paper: Int = 0,
        colorPanel: Boolean = false,
    ) = nativeSetDisplay(handle, epaper, fullRefreshEvery, flash, textDarkness, saturation, previewMs, background, night, paper, colorPanel)
    fun refresh(full: Boolean) = nativeRefresh(handle, full)

    fun stats(out: FloatArray) = nativeStats(handle, out)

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
            EVENT_LINK -> onLink?.invoke()
            EVENT_SELECTION -> onSelection?.invoke()
            EVENT_COMMENT -> onComment?.invoke()
            EVENT_EDIT -> onEdit?.invoke(value)
        }
    }

    private external fun nativeCreate(density: Float, cacheBytes: Long, cacheDir: String?): Long
    private external fun nativeDestroy(handle: Long)
    private external fun nativeOpenFd(handle: Long, fd: Int, password: String?): Int
    private external fun nativePageCount(handle: Long): Int
    private external fun nativeGpuAttach(handle: Long, contextLost: Boolean): Int
    private external fun nativeGpuDetach(handle: Long, contextLost: Boolean)
    private external fun nativeResize(handle: Long, width: Int, height: Int)
    private external fun nativeDraw(handle: Long, frameTimeNs: Long): Int
    private external fun nativeTouch(handle: Long, count: Int, ids: IntArray, xy: FloatArray, timeNs: Long, cancelled: Boolean)
    private external fun nativeSetTool(handle: Long, tool: Int, color: Int, width: Float, opacity: Float)
    private external fun nativeStylus(handle: Long, phase: Int, x: Float, y: Float, pressure: Float, eraser: Boolean, timeNs: Long): Boolean
    private external fun nativeEditState(handle: Long): Int
    private external fun nativeUndo(handle: Long)
    private external fun nativeRedo(handle: Long)
    private external fun nativeSaveFd(handle: Long, fd: Int, append: Boolean): Int
    private external fun nativeSetPaged(handle: Long, paged: Boolean)
    private external fun nativeSetLayout(handle: Long, horizontal: Boolean, spreads: Int, rightToLeft: Boolean)
    private external fun nativeSetTapTurns(handle: Long, on: Boolean)
    private external fun nativeTurn(handle: Long, delta: Int)
    private external fun nativeGoToPage(handle: Long, page: Int)
    private external fun nativeCurrentPage(handle: Long): Int
    private external fun nativeFit(handle: Long)
    private external fun nativeTrim(handle: Long, level: Int)
    private external fun nativeZoomBy(handle: Long, factor: Float)
    private external fun nativeZoomAt(handle: Long, factor: Float, x: Float, y: Float)
    private external fun nativeScroll(handle: Long, dx: Float, dy: Float)
    private external fun nativeSetDisplay(handle: Long, epaper: Boolean, fullEvery: Int, flash: Boolean, darkness: Float, saturation: Float, previewMs: Int, background: Int, night: Boolean, paper: Int, colorPanel: Boolean)
    private external fun nativeRefresh(handle: Long, full: Boolean)
    private external fun nativeStats(handle: Long, out: FloatArray)
    private external fun nativeGoTo(handle: Long, page: Int, y: Float)
    private external fun nativeOutline(handle: Long): Long
    private external fun nativeTakeLink(handle: Long): ByteArray?
    private external fun nativeCommentsLoad(handle: Long)
    private external fun nativeCommentsState(handle: Long, out: IntArray)
    private external fun nativeComment(handle: Long, index: Int, ints: IntArray): ByteArray?
    private external fun nativeCommentShow(handle: Long, index: Int)
    private external fun nativeCommentUnmark(handle: Long)
    private external fun nativeLayerRows(handle: Long): Int
    private external fun nativeLayerRow(handle: Long, row: Int, out: IntArray): ByteArray?
    private external fun nativeSetLayer(handle: Long, layer: Int, visible: Boolean)
    private external fun nativeResetLayers(handle: Long)
    private external fun nativeSelectAt(handle: Long, x: Float, y: Float): Boolean
    private external fun nativeSelectClear(handle: Long)
    private external fun nativeSelection(handle: Long, out: FloatArray)
    private external fun nativeSelectionText(handle: Long): ByteArray?
    private external fun nativeSearch(handle: Long, query: ByteArray, matchCase: Boolean, wholeWords: Boolean, accents: Boolean)
    private external fun nativeSearchClear(handle: Long)
    private external fun nativeSearchState(handle: Long, out: IntArray)
    private external fun nativeSearchGet(handle: Long, index: Int, out: IntArray): ByteArray?
    private external fun nativeSearchShow(handle: Long, index: Int)
    private external fun nativeSearchStep(handle: Long, direction: Int): Int
    private external fun nativeOutlineCurrent(handle: Long, outline: Long): Int
    private external fun nativeReadingPoint(handle: Long, y: FloatArray): Int
    private external fun nativeFingerprint(handle: Long): String?
    private external fun nativeDocumentPrefs(handle: Long, out: IntArray): String?

    companion object {
        const val STATUS_OK = 0
        const val STATUS_PASSWORD = 4
        const val STATS_SIZE = 20

        const val DRAW_AGAIN = 1
        const val DRAW_PRESENT = 2
        const val UPDATE_NORMAL = 0
        const val UPDATE_FAST = 1
        const val UPDATE_QUALITY = 2
        const val UPDATE_FULL = 3

        fun updateOf(drawResult: Int): Int = (drawResult shr 2) and 3

        private const val EVENT_MENU = 1
        private const val EVENT_PAGE = 2
        private const val EVENT_LINK = 3
        private const val EVENT_SELECTION = 4
        private const val EVENT_COMMENT = 5
        private const val EVENT_EDIT = 6

        const val TOOL_NONE = 0
        const val TOOL_PEN = 1
        const val TOOL_HIGHLIGHTER = 2
        const val TOOL_ERASER = 3
        const val STYLUS_DOWN = 0
        const val STYLUS_MOVE = 1
        const val STYLUS_UP = 2
        const val STYLUS_CANCEL = 3
        const val EDIT_CAN_UNDO = 1
        const val EDIT_CAN_REDO = 2
        const val EDIT_DIRTY = 4
        const val EDIT_READ_ONLY = 8
        const val EDIT_ERROR_READ_ONLY = 1
        const val EDIT_ERROR_FAILED = 2
        const val TAPPED_COMMENT = -1

        @JvmStatic private external fun nativeOutlineClose(outline: Long)
        @JvmStatic private external fun nativeOutlineStrings(outline: Long, labels: Boolean): Array<ByteArray>
        @JvmStatic private external fun nativeOutlineInts(outline: Long): IntArray
        @JvmStatic private external fun nativeOutlineYs(outline: Long): FloatArray

        internal fun closeOutline(outline: Long) = nativeOutlineClose(outline)

        @JvmStatic private external fun nativeThumbnail(fd: Int, width: Int, size: IntArray): ByteArray?
        @JvmStatic private external fun nativeSetFontDir(dir: String)

        /**
         * Substitute fonts for text whose font the file does not carry: shipped in the assets, copied once per
         * app version to a folder the engine can read by path. Call before the first canvas or thumbnail.
         */
        fun useFonts(context: android.content.Context) {
            val dir = java.io.File(context.noBackupFilesDir, "fonts")
            val version = "${BuildConfig.VERSION_CODE}-${BuildConfig.VERSION_NAME}"
            val mark = java.io.File(dir, ".version")
            if (!mark.exists() || mark.readText() != version) {
                dir.mkdirs()
                for (name in context.assets.list("fonts").orEmpty()) {
                    context.assets.open("fonts/$name").use { input ->
                        java.io.File(dir, name).outputStream().use { input.copyTo(it) }
                    }
                }
                mark.writeText(version)
                // Page images saved with other fonts would come back without their text: start the cache afresh.
                java.io.File(context.cacheDir, "pages").deleteRecursively()
            }
            nativeSetFontDir(dir.path)
        }

        /** A picture of the first page, width pixels wide; null when the file cannot be read. Any thread. */
        fun thumbnail(fd: Int, width: Int): android.graphics.Bitmap? {
            val size = IntArray(2)
            val pixels = nativeThumbnail(fd, width, size) ?: return null
            return android.graphics.Bitmap.createBitmap(size[0], size[1], android.graphics.Bitmap.Config.ARGB_8888)
                .apply { copyPixelsFromBuffer(java.nio.ByteBuffer.wrap(pixels)) }
        }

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

data class SearchState(val active: Boolean, val done: Boolean, val count: Int, val pagesSearched: Int, val current: Int)

data class SearchMatch(val index: Int, val page: Int, val before: String, val match: String, val after: String)

/** The text selection; [bounds] in pixels of the view (may lie off screen). */
data class Selection(val active: Boolean, val page: Int, val dragging: Boolean, val bounds: RectF)

/** A row of the layer panel: a layer, or a label when [layer] is -1. */
data class LayerRow(val row: Int, val layer: Int, val depth: Int, val visible: Boolean, val locked: Boolean, val name: String)

data class CommentsState(val active: Boolean, val done: Boolean, val count: Int, val pagesScanned: Int)

/** A note or markup annotation with the replies made to it; [color] is 0xRRGGBB. */
data class Comment(
    val index: Int,
    val page: Int,
    val type: String,
    val author: String,
    val subject: String,
    val date: String,
    val state: String,
    val text: String,
    val color: Int?,
    val replies: List<Reply>,
) {
    data class Reply(val author: String, val date: String, val text: String)
}

/** The file's own wishes: right to left, spreads (null: it says nothing), the title to show instead of the name. */
data class DocumentPrefs(val rightToLeft: Boolean, val spreads: Int?, val title: String?)
