// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import android.view.KeyEvent
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.OutlinedTextField
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.withStyle
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.runtime.mutableIntStateOf
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.compose.ui.viewinterop.AndroidView
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class MainActivity : ComponentActivity() {
    private var pending by mutableStateOf<Uri?>(null)

    /** Set by the viewer while it is shown: turns pages from keys. Returns true when the key was used. */
    var keyTurn: ((KeyEvent) -> Boolean)? = null

    /** The open document's canvas, for memory pressure. */
    var trimMemory: ((Int) -> Unit)? = null

    /** Set by the viewer while it is shown: saves the reading position on pause. */
    var savePosition: (() -> Unit)? = null

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        // Hidden or running low: keep a small cache. In the background list or critical: free everything.
        val canvasLevel = when {
            level >= TRIM_MEMORY_BACKGROUND || level == TRIM_MEMORY_RUNNING_CRITICAL -> 2
            else -> 1
        }
        android.util.Log.i("LaminaReader", "trim memory: system level $level, canvas level $canvasLevel")
        trimMemory?.invoke(canvasLevel)
    }

    override fun onLowMemory() {
        super.onLowMemory()
        trimMemory?.invoke(2)
    }

    override fun onPause() {
        super.onPause()
        savePosition?.invoke()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        // Debug builds: create the app's own files folder, where test documents are copied with adb.
        if (BuildConfig.DEBUG) getExternalFilesDir(null)
        pending = documentFrom(intent)
        val settings = ReaderSettings(this)
        val recents = RecentsStore(this)
        setContent {
            ReaderTheme {
                var document by remember { mutableStateOf(pending) }
                var showSettings by remember { mutableStateOf(false) }
                LaunchedEffect(pending) { if (pending != null) document = pending }
                val doc = document
                when {
                    showSettings && doc == null -> {
                        BackHandler { showSettings = false }
                        SettingsScreen(settings, onClose = { showSettings = false })
                    }
                    doc == null -> Library(
                        recents = recents.items,
                        settings = settings,
                        onOpen = { document = it },
                        onSettings = { showSettings = true },
                        onDelete = { r ->
                            recents.remove(r.fingerprint)
                            settings.clearPos(r.fingerprint)
                        },
                    )
                    // A document that arrives while another is open replaces it: a new viewer, the old one released.
                    // Settings open over the viewer, which stays alive underneath.
                    else -> key(doc) {
                        Box(Modifier.fillMaxSize()) {
                            Viewer(
                                doc, settings, recents,
                                onClose = { document = null; pending = null },
                                onSettings = { showSettings = true },
                            )
                            if (showSettings) {
                                BackHandler { showSettings = false }
                                SettingsScreen(settings, onClose = { showSettings = false })
                            }
                        }
                    }
                }
            }
        }
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (keyTurn?.invoke(event) == true) return true
        return super.dispatchKeyEvent(event)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        documentFrom(intent)?.let { pending = it }
    }

    /** A document given by another app, or (debug builds) a file named by the "path" extra. */
    private fun documentFrom(intent: Intent?): Uri? {
        if (intent == null) return null
        if (intent.action == Intent.ACTION_VIEW) return intent.data
        if (BuildConfig.DEBUG) {
            // Panel tuning trials: --ei preview_ms 40 --es fast_mode A2P
            Epaper.tuning = Epaper.Tuning(intent.getIntExtra("preview_ms", 0), intent.getStringExtra("fast_mode"))
            intent.getStringExtra("path")?.let { return Uri.fromFile(File(it)) }
        }
        return null
    }
}

@Composable
private fun Viewer(uri: Uri, settings: ReaderSettings, recents: RecentsStore, onClose: () -> Unit, onSettings: () -> Unit) {
    val context = LocalContext.current
    val activity = context as? MainActivity
    val density = context.resources.displayMetrics.density
    val canvas = remember {
        // tile_size 0 keeps the canvas default of 512 px. Calibrated on the SHIELD (armeabi-v7a, 2 GiB):
        // cold first tile 256/384/512 = 400-447 / 411-436 / 390-444 ms; tiles 37 / 21 / 13; total render
        // ~1.9 / 1.9 / 1.8 s; warm reopen first tile 176 ms with 512 and 256 alike. 512 confirmed; the
        // parameter stays exposed for e-paper or devices where a smaller tile pays off.
        NativeCanvas(density, tileCacheBytes(context), pageCacheBytes(context), tileCacheDir(context).absolutePath,
            0, 0).also { it.setTapMenu(true) }  // a centre tap shows or hides the reading chrome
    }
    var status by remember { mutableStateOf<Int?>(null) }
    var openStartNs by remember { mutableStateOf(0L) }
    var password by remember { mutableStateOf<String?>(null) }
    var passwordWrong by remember { mutableStateOf(false) }
    var openAttempt by remember { mutableIntStateOf(0) }
    var view by remember { mutableStateOf<CanvasView?>(null) }
    var page by remember { mutableIntStateOf(0) }
    var pageCount by remember { mutableIntStateOf(0) }
    var pagesIndexed by remember { mutableIntStateOf(0) }
    var contentShown by remember { mutableStateOf(false) }
    var loadPercent by remember { mutableIntStateOf(0) }
    var menu by remember { mutableStateOf(false) }
    var epaperSettings by remember { mutableStateOf(false) }
    val title = remember(uri) { displayName(context, uri) }
    val epaper = settings.epaper
    // Contents: the outline, read once the document is open, and the section being read while it shows.
    var recordedFingerprint by remember { mutableStateOf("") }
    var recordedPageCount by remember { mutableIntStateOf(0) }
    var outline by remember { mutableStateOf(Outline.EMPTY) }
    val tree = remember(outline) { OutlineTree(outline.items) }
    var contents by remember { mutableStateOf(false) }
    var section by remember { mutableIntStateOf(-1) }
    var searchOpen by remember { mutableStateOf(false) }
    var query by remember { mutableStateOf("") }
    val hits = remember { mutableStateListOf<SearchHit>() }
    var nextSearchPage by remember { mutableIntStateOf(0) }
    var hitIndex by remember { mutableIntStateOf(-1) }
    var fingerprint by remember { mutableStateOf("") }
    var goToOpen by remember { mutableStateOf(false) }
    val thumbnails = remember { PageThumbnails(canvas) }
    val bookmarks = remember { Bookmarks(context) }
    val scope = rememberCoroutineScope()
    val wide = LocalConfiguration.current.screenWidthDp >= 840  // expanded width: the sheet docks beside the page

    // Display settings go to the canvas whenever they change.
    LaunchedEffect(epaper, settings.fullRefreshEvery, settings.textDarkness, settings.paged, settings.spread, settings.turnWith, settings.nightMode, view) {
        canvas.setDisplay(
            epaper = epaper,
            fullRefreshEvery = settings.fullRefreshEvery,
            flash = Epaper.panel == null,  // the panel does full refreshes itself where it can
            textDarkness = if (epaper) settings.textDarkness.toFloat() else 0f,
            saturation = 1f,
            previewMs = Epaper.tuning.previewMs,
            invert = settings.nightMode && !epaper,  // PDF night mode; e-paper ignores it
        )
        canvas.setPaged(settings.paged)
        canvas.setSpread(!epaper && settings.spread)  // a tablet LCD reading mode; e-paper stays single page
        canvas.setTapTurns(settings.turnWith != ReaderSettings.TURN_KEYS)
        view?.panel = if (epaper) Epaper.panel else null
        page = canvas.currentPage
    }
    LaunchedEffect(fingerprint) { bookmarks.open(fingerprint) }
    // Opening reads the file off the main thread. A password that fails leaves the canvas as it was and
    // dialog; a right one replaces the document, so the same canvas serves every retry.
    LaunchedEffect(uri, password, openAttempt) {
        openStartNs = System.nanoTime()
        status = withContext(Dispatchers.IO) {
            openDescriptor(context, uri)?.use { pfd -> canvas.open(pfd.fd, password) } ?: -1
        }
        passwordWrong = status == NativeCanvas.STATUS_PASSWORD && password != null
        if (status == NativeCanvas.STATUS_OK) {
            fingerprint = withContext(Dispatchers.IO) { canvas.fingerprint() }
            pageCount = canvas.pageCount
            page = canvas.currentPage
        }
        android.util.Log.i("LaminaReader", "open $uri: status $status, $pageCount pages, e-paper $epaper")
    }
    /** Adds a bookmark on the page on screen at its current point and zoom, or removes its bookmark. */
    fun toggleBookmark() {
        if (fingerprint.isEmpty() || status != NativeCanvas.STATUS_OK || pageCount <= 0) return
        val pos = canvas.viewPos()
        if (pos.size < 4) return
        val p = pos[0].toInt().coerceIn(0, pageCount - 1)
        if (bookmarks.has(p)) {
            bookmarks.remove(p)
            return
        }
        scope.launch {
            val label = withContext(Dispatchers.IO) { canvas.pageLabel(p) }
            bookmarks.put(
                Bookmark(
                    page = p, x = pos[1], y = pos[2], zoom = pos[3],
                    label = label.ifEmpty { (p + 1).toString() },
                    time = System.currentTimeMillis(),
                ),
            )
        }
    }
    fun saveView() {
        if (fingerprint.isEmpty() || status != NativeCanvas.STATUS_OK || pageCount <= 0) return
        val pos = canvas.viewPos()
        if (pos.size < 4) return
        val p = pos[0].toInt()
        if (p !in 0 until pageCount) return
        settings.savePos(fingerprint, p, pos[1], pos[2], pos[3], settings.paged)
    }
    // A large page can take a long time to load and render: the canvas presents blank frames meanwhile,
    // so wait for a presented frame with a tile on the GPU (tiles_cached, presents) before hiding the
    // placeholder. pageCount is known as soon as the document is adopted, so it shows up right away.
    LaunchedEffect(status, pageCount) {
        if (status != NativeCanvas.STATUS_OK || pageCount <= 0 || contentShown) return@LaunchedEffect
        val s = FloatArray(NativeCanvas.STATS_SIZE)
        while (true) {
            canvas.stats(s)
            loadPercent = s[20].toInt()
            if (s[5] > 0f && s[16] > 0f) {
                contentShown = true
                android.util.Log.i("LaminaReader", "first tile: %.0f ms after open".format((System.nanoTime() - openStartNs) / 1_000_000.0))
                break
            }
            delay(200)
        }
    }
    // A document whose page tree is read in the background: poll how many pages are indexed, then
    // restore the remembered view and read the outline (it needs the full page tree).
    LaunchedEffect(pageCount, status, fingerprint) {
        if (status != NativeCanvas.STATUS_OK) return@LaunchedEffect
        val s = FloatArray(NativeCanvas.STATS_SIZE)
        while (true) {
            canvas.stats(s)
            pagesIndexed = s[19].toInt()
            val actual = canvas.pageCount
            if (actual != pageCount) {
                pageCount = actual  // indexing stopped early: the layout has fewer pages
                return@LaunchedEffect
            }
            if (pagesIndexed >= pageCount) break
            delay(500)
        }
        while (view == null) delay(50)
        if (fingerprint.isNotEmpty()) {
            settings.savedPos(fingerprint)?.let { pos ->
                if (pageCount > 0) {
                    val target = pos.page.coerceIn(0, pageCount - 1)  // a partial index may be shorter
                    canvas.setPaged(pos.paged)
                    canvas.setPos(target, pos.x, pos.y, pos.zoom)
                    page = canvas.currentPage
                }
            }
        }
        outline = withContext(Dispatchers.IO) { canvas.outline() }
    }
    // Remember the document in the library as soon as it is open, without waiting for the page tree index.
    LaunchedEffect(status, fingerprint, pageCount, uri) {
        if (status != NativeCanvas.STATUS_OK || fingerprint.isEmpty() || pageCount <= 0) return@LaunchedEffect
        // A URI whose read grant cannot be persisted would be a dead entry after a restart: only file
        // URIs (debug documents) and persisted grants go into the library.
        val recentable = uri.scheme == "file" ||
            context.contentResolver.persistedUriPermissions.any { it.uri == uri && it.isReadPermission }
        if (!recentable) return@LaunchedEffect
        if (recordedFingerprint != fingerprint || recordedPageCount != pageCount) {
            recordedFingerprint = fingerprint
            recordedPageCount = pageCount
            recents.record(
                Recent(
                    fingerprint = fingerprint,
                    uri = uri.toString(),
                    name = title,
                    pageCount = pageCount,
                    lastOpened = System.currentTimeMillis(),
                    coverPath = Covers.path(context, fingerprint).absolutePath,
                ),
            )
        }
    }
    // The cover is rendered once the first tile is on screen, so it does not decode page 0 a second time
    // while the page itself is still loading. Covers coalesces per fingerprint, times out and runs the
    // blocking native call off this coroutine (a failed or late cover never holds back the recent entry).
    LaunchedEffect(status, fingerprint, contentShown, uri) {
        if (status != NativeCanvas.STATUS_OK || fingerprint.isEmpty() || !contentShown) return@LaunchedEffect
        val recentable = uri.scheme == "file" ||
            context.contentResolver.persistedUriPermissions.any { it.uri == uri && it.isReadPermission }
        if (!recentable) return@LaunchedEffect
        withContext(NonCancellable + Dispatchers.IO) {
            Covers.render(context.applicationContext, uri, fingerprint)
        }
    }
    // Remember the view a moment after the page changes.
    LaunchedEffect(page, fingerprint, pagesIndexed) {
        if (fingerprint.isEmpty() || status != NativeCanvas.STATUS_OK || pageCount <= 0 || pagesIndexed < pageCount) return@LaunchedEffect
        delay(500)
        saveView()
    }
    var highlightRun by remember { mutableStateOf(0) }
    fun clearSearchState() {
        highlightRun++
        canvas.cancelSearch()
        hits.clear()
        hitIndex = -1
        nextSearchPage = 0
        canvas.setHighlight(-1, FloatArray(0))
    }
    fun startSearchWindow(fromPage: Int) {
        if (query.isBlank() || pageCount <= 0) return
        val first = fromPage.coerceAtLeast(0)
        if (first >= pageCount) {
            nextSearchPage = pageCount
            return
        }
        val last = minOf(pageCount - 1, first + 499)
        nextSearchPage = last + 1
        canvas.search(query, settings.searchFlags, first, last)
    }
    fun closeSearch() {
        searchOpen = false
        clearSearchState()
        if (epaper) canvas.refresh(full = true)
    }
    fun openHit(i: Int) {
        if (i < 0 || i >= hits.size) return
        val h = hits[i]
        hitIndex = i
        val flags = settings.searchFlags
        // Every match of the page is highlighted, not only the active one. The engine reports each
        // match's character index on the page (matchIndex) and its length (matchCount); the hits found
        // on the page give every match to draw. A page with thousands of matches cannot flood the
        // highlight buffer: at most 100 matches and 500 quads (4000 floats).
        // N calls to matchQuads take hundreds of ms on a dense page on the SHIELD, so they run off the
        // main thread; a newer openHit (or closing the search) discards the result.
        val run = ++highlightRun
        val page = h.page
        val activeIndex = h.matchIndex
        val text = query
        val indices = hits.filter { it.page == page }.take(HIGHLIGHT_MAX_MATCHES).map { it.matchIndex }
        scope.launch {
            val started = System.nanoTime()
            val buf = FloatArray(HIGHLIGHT_MAX_QUADS * 8)
            var filled = 0
            var active = FloatArray(0)
            val (quads, centre) = withContext(Dispatchers.Default) {
                for (mi in indices) {
                    val q = canvas.matchQuads(page, text, flags, mi)
                    if (mi == activeIndex) active = q
                    if (filled >= buf.size) continue
                    val n = minOf(q.size, buf.size - filled)
                    if (n > 0) {
                        System.arraycopy(q, 0, buf, filled, n)
                        filled += n
                    }
                }
                if (active.isEmpty()) active = canvas.matchQuads(page, text, flags, activeIndex)
                val elapsedMs = (System.nanoTime() - started) / 1_000_000.0
                android.util.Log.i(
                    "LaminaReader",
                    "search highlight page ${page + 1}: ${indices.size} matches, ${filled / 8} quads, %.1f ms".format(elapsedMs),
                )
                Pair(if (filled == buf.size) buf else buf.copyOf(filled), active)
            }
            if (run != highlightRun) return@launch
            if (quads.isNotEmpty()) {
                canvas.setHighlight(page, quads)
                if (centre.isNotEmpty()) {
                    var ys = 0f
                    for (k in 0 until 4) ys += centre[k * 2 + 1]
                    canvas.goTo(page, (ys / 4f).coerceIn(0f, 0.95f))
                } else {
                    canvas.goTo(page, 0f)
                }
            } else {
                canvas.setHighlight(page, FloatArray(0))
                canvas.goTo(page, 0f)
            }
            if (epaper) {
                searchOpen = false
                canvas.refresh(full = true)
            }
        }
    }
    LaunchedEffect(searchOpen, query, settings.searchFlags) {
        if (!searchOpen) return@LaunchedEffect
        clearSearchState()
        if (query.isBlank()) return@LaunchedEffect
        delay(250)  // debounce while typing
        startSearchWindow(0)
    }
    LaunchedEffect(outline, contents) {
        while (contents && outline.items.isNotEmpty()) {
            section = withContext(Dispatchers.Default) { canvas.currentSection(outline) }
            delay(400)
        }
    }
    DisposableEffect(outline) {
        val held = outline  // this one, not whatever the state holds when the effect ends
        onDispose { held.close() }
    }
    DisposableEffect(Unit) {
        canvas.onPage = { page = it }
        canvas.onMenu = {
            // Hiding the LCD chrome closes the panels that open from it; e-paper keeps its own menu.
            if (!epaper && menu) {
                contents = false
                if (searchOpen) closeSearch()
            }
            if (!menu) page = canvas.currentPage  // the chrome opens on the page on screen
            menu = !menu
        }
        canvas.onMatch = { p, matchIndex, matchCount, snippet, offset, length ->
            if (hits.size >= 500) canvas.cancelSearch()
            else hits.add(SearchHit(p, matchIndex, matchCount, snippet, offset, length))
        }
        activity?.trimMemory = { canvas.trim(it) }
        activity?.savePosition = { saveView() }
        onDispose {
            saveView()
            thumbnails.close()
            canvas.onMatch = null
            canvas.cancelSearch()
            canvas.setHighlight(-1, FloatArray(0))
            activity?.keyTurn = null
            activity?.trimMemory = null
            activity?.savePosition = null
            // Stop the render thread before the canvas goes.
            view?.release()
            view?.let { (it.parent as? android.view.ViewGroup)?.removeView(it) }
            canvas.release()
        }
    }
    // Immersion: the system bars stay hidden; a swipe from the edge brings them back for a moment. Showing
    // them with the menu on Android 8 moves the SurfaceView's layer under the running app, so they are not
    // brought back by the menu (the e-paper screen has always worked this way).
    DisposableEffect(menu, activity) {
        val window = activity?.window
        val controller = window?.let { WindowCompat.getInsetsController(it, it.decorView) }
        if (controller != null) {
            controller.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsetsCompat.Type.systemBars())
        }
        onDispose { controller?.show(WindowInsetsCompat.Type.systemBars()) }
    }
    DisposableEffect(epaper, settings.turnWith) {
        val volume = epaper && settings.turnWith != ReaderSettings.TURN_TAPS
        activity?.keyTurn = { e ->
            val zoom = when (e.keyCode) {
                KeyEvent.KEYCODE_ZOOM_IN -> 2f
                KeyEvent.KEYCODE_ZOOM_OUT -> 0.5f
                else -> 0f
            }
            if (zoom > 0f && e.action == KeyEvent.ACTION_DOWN) canvas.zoomBy(zoom)
            val delta = when (e.keyCode) {
                KeyEvent.KEYCODE_PAGE_DOWN -> 1
                KeyEvent.KEYCODE_PAGE_UP -> -1
                KeyEvent.KEYCODE_VOLUME_DOWN -> if (volume) 1 else 0
                KeyEvent.KEYCODE_VOLUME_UP -> if (volume) -1 else 0
                else -> 0
            }
            if (delta != 0 && e.action == KeyEvent.ACTION_DOWN) canvas.turn(delta)
            delta != 0 || zoom > 0f
        }
        onDispose { activity?.keyTurn = null }
    }
    fun closeMenu() {
        menu = false
        canvas.refresh(full = true)  // clears the menu's ghost
    }
    fun pick(item: OutlineItem) {
        canvas.goTo(item.page, item.y)
        if (epaper) {
            contents = false
            closeMenu()
        } else if (!wide) {
            contents = false
        }
    }
    BackHandler {
        when {
            searchOpen -> closeSearch()
            goToOpen -> goToOpen = false
            epaperSettings -> { epaperSettings = false; canvas.refresh(full = true) }
            contents && (epaper || !wide) -> { contents = false; if (epaper) canvas.refresh(full = true) }
            !epaper && wide && contents -> contents = false  // the docked sheet closes first
            epaper && menu -> closeMenu()
            !epaper && !menu -> menu = true  // the first back shows the chrome
            else -> onClose()                // with the chrome shown, back returns to the library
        }
    }

    // The canvas fills the screen in every mode; the reading chrome and the contents sheet overlay it
    // instead of resizing it (a SurfaceView that changes size leaves its hole and layer misplaced).
    Box(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.background)) {
        Box(Modifier.fillMaxSize()) {
                AndroidView(factory = { ctx -> CanvasView(ctx, canvas).also { view = it } }, modifier = Modifier.fillMaxSize())
                // Dimming: a scrim over the page (0..80 %), not the screen's brightness; e-paper keeps its contrast.
                if (!epaper && settings.brightness > 0) {
                    Box(Modifier.fillMaxSize().background(Color.Black.copy(alpha = settings.brightness / 100f)))
                }
                when (status) {
                    null, NativeCanvas.STATUS_OK -> {}
                    NativeCanvas.STATUS_PASSWORD -> PasswordDialog(
                        wrong = passwordWrong,
                        onSubmit = { pwd ->
                            passwordWrong = false
                            password = pwd
                            openAttempt++
                        },
                        onCancel = onClose,
                    )
                    NativeCanvas.STATUS_MEMORY -> Message(stringResource(R.string.open_too_large))
                    else -> Message(stringResource(R.string.open_failed))
                }
                // No clickable modifier: touches must keep reaching the CanvasView underneath. No page
                // frame either: it would mislead about the shape of a page that is not portrait A4.
                if (status == NativeCanvas.STATUS_OK && pageCount > 0 && !contentShown) {
                    Column(
                        Modifier.align(Alignment.Center),
                        horizontalAlignment = Alignment.CenterHorizontally,
                    ) {
                        if (!epaper) CircularProgressIndicator()
                        Text(
                            if (loadPercent > 0) stringResource(R.string.rendering_page_progress, page + 1, pageCount, loadPercent)
                            else stringResource(R.string.rendering_page, page + 1, pageCount),
                            Modifier.padding(top = 12.dp),
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
                if (epaper && settings.showPageNumber && pageCount > 0 && !menu) {
                    EpaperPageNumber(page, pageCount, Modifier.align(Alignment.BottomEnd))
                }
                if (!epaper && pageCount > 1 && pagesIndexed < pageCount) {
                    Text(
                        stringResource(R.string.indexing_pages, pagesIndexed, pageCount),
                        Modifier.align(Alignment.BottomStart).safeDrawingPadding().padding(8.dp)
                            .background(Color(0xCC000000)).padding(horizontal = 10.dp, vertical = 6.dp),
                        color = Color.White,
                        fontSize = 13.sp,
                    )
                }
                if (epaper && menu) {
                    EpaperMenu(
                        title = title,
                        page = page,
                        count = pageCount,
                        darkness = settings.textDarkness,
                        onClose = ::closeMenu,
                        onLibrary = onClose,
                        onGoToPage = { canvas.goToPage(it) },
                        onFit = { canvas.fit() },
                        onDarkness = { settings.textDarkness = (settings.textDarkness + 1) % 4 },
                        onRefresh = { canvas.refresh(full = true) },
                        onSettings = { epaperSettings = true },
                        onContents = if (outline.items.isNotEmpty()) ({ contents = true }) else null,
                        onSearch = { closeMenu(); searchOpen = true },
                    )
                }
                if (!epaper && menu && pageCount > 0) {
                    ReaderBar(
                        canvas = canvas,
                        page = page,
                        pageCount = pageCount,
                        onGoToPage = { canvas.goToPage(it); page = canvas.currentPage },
                        onPage = { page = it },
                        bookmarked = bookmarks.items.any { it.page == page },
                        onBookmarkToggle = ::toggleBookmark,
                        nightMode = settings.nightMode,
                        onNightToggle = { settings.nightMode = !settings.nightMode },
                        brightness = settings.brightness,
                        onBrightness = { settings.brightness = it },
                        modifier = Modifier.align(Alignment.BottomCenter),
                    )
                }
                if (BuildConfig.DEBUG && !menu && !contents) {
                    Column(Modifier.align(Alignment.TopEnd).safeDrawingPadding().padding(8.dp), horizontalAlignment = Alignment.End) {
                        TextButton(onClick = { settings.debugOverlay = !settings.debugOverlay }) { Text(stringResource(R.string.overlay)) }
                        if (settings.debugOverlay) DeveloperOverlay(canvas)
                    }
                }
                if (epaper && contents) {
                    EpaperContents(tree, section, ::pick, onClose = { contents = false; canvas.refresh(full = true) })
                }
                if (epaperSettings) {
                    SettingsScreen(settings, onClose = { epaperSettings = false; menu = false; canvas.refresh(full = true) }, epaper = true)
                }
                if (goToOpen) {
                    GoToPageDialog(
                        canvas = canvas,
                        pageCount = pageCount,
                        onGo = { p ->
                            canvas.goToPage(p)
                            page = canvas.currentPage
                            goToOpen = false
                        },
                        onClose = { goToOpen = false },
                    )
                }
                if (searchOpen) {
                    SearchPanel(
                        query = query,
                        onQueryChange = { query = it },
                        flags = settings.searchFlags,
                        onFlagsChange = { settings.searchFlags = it },
                        hits = hits,
                        current = hitIndex,
                        hasMore = nextSearchPage < pageCount,
                        onMore = { startSearchWindow(nextSearchPage) },
                        onPick = ::openHit,
                        onPrev = { if (hits.isNotEmpty()) openHit(if (hitIndex > 0) hitIndex - 1 else hits.size - 1) },
                        onNext = { if (hits.isNotEmpty()) openHit(if (hitIndex + 1 < hits.size) hitIndex + 1 else 0) },
                        onClose = ::closeSearch,
                        modifier = Modifier.align(Alignment.TopStart).fillMaxHeight()
                            .then(if (!epaper) Modifier.statusBarsPadding().padding(top = 56.dp) else Modifier)
                            .width(if (wide) 380.dp else 320.dp),
                    )
                }
        }
        // Contents on LCD: docked beside the page or over a scrim; the canvas keeps its size underneath.
        if (!epaper && contents) {
            if (!wide) {
                Box(
                    Modifier.fillMaxSize().background(Color(0x52000000))
                        .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) { contents = false },
                )
            }
            ContentsSheet(
                tree, section, ::pick,
                thumbnails = thumbnails, pageCount = pageCount,
                onPickPage = { p ->
                    canvas.goToPage(p)
                    page = canvas.currentPage
                    if (!wide) contents = false
                },
                bookmarks = bookmarks.items,
                onPickBookmark = { bm ->
                    canvas.setPos(bm.page, bm.x, bm.y, bm.zoom)
                    page = canvas.currentPage
                    contents = false
                },
                onDeleteBookmark = { bm -> bookmarks.remove(bm.page) },
                modifier = Modifier.statusBarsPadding().padding(top = 56.dp),  // below the top bar
            )
        }
        if (!epaper && menu) {
            ViewerTopBar(
                title = title,
                onBack = onClose,
                onContents = if (outline.items.isNotEmpty()) ({ contents = !contents }) else null,
                onSearch = { if (searchOpen) closeSearch() else searchOpen = true },
                onSettings = onSettings,
                page = page,
                pageCount = pageCount,
                onGoTo = { goToOpen = true },
            )
        }
    }
}

/** Top app bar: back to the library, the title, the page indicator, the search and contents buttons. */
@Composable
private fun ViewerTopBar(
    title: String,
    onBack: () -> Unit,
    onContents: (() -> Unit)?,
    onSearch: (() -> Unit)? = null,
    onSettings: (() -> Unit)? = null,
    page: Int = 0,
    pageCount: Int = 0,
    onGoTo: (() -> Unit)? = null,
) {
    Row(
        Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surface).statusBarsPadding().height(56.dp)
            // The bar sits over the page: taps on it must not reach the canvas through its empty areas.
            .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) {},
        verticalAlignment = Alignment.CenterVertically,
    ) {
        TextButton(onClick = onBack) { Text("‹ " + stringResource(R.string.library), fontSize = 16.sp) }
        Text(
            title,
            Modifier.weight(1f).padding(horizontal = 8.dp),
            fontSize = 18.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
        if (onGoTo != null && pageCount > 0) {
            TextButton(onClick = onGoTo) { Text("${page + 1} / $pageCount", fontSize = 14.sp) }
        }
        if (onSearch != null) TextButton(onClick = onSearch) { Text(stringResource(R.string.search), fontSize = 16.sp) }
        if (onContents != null) TextButton(onClick = onContents) { Text(stringResource(R.string.contents), fontSize = 16.sp) }
        if (onSettings != null) TextButton(onClick = onSettings) { Text(stringResource(R.string.settings), fontSize = 16.sp) }
    }
}

/** Asks for the password of an encrypted document; a wrong one shows an error and asks again. */
@Composable
private fun PasswordDialog(wrong: Boolean, onSubmit: (String) -> Unit, onCancel: () -> Unit) {
    var text by remember { mutableStateOf("") }
    Box(
        Modifier.fillMaxSize().background(Color(0x52000000))
            .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) {},
    ) {
        // Near the top: the keyboard never covers the field and its buttons in either orientation.
        Column(
            Modifier.align(Alignment.TopCenter).padding(top = 72.dp).width(360.dp)
                .background(MaterialTheme.colorScheme.surface).padding(16.dp)
                .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) {},
        ) {
            Text(stringResource(R.string.password_title), fontSize = 16.sp, fontWeight = FontWeight.Medium)
            OutlinedTextField(
                value = text,
                onValueChange = { text = it },
                singleLine = true,
                visualTransformation = PasswordVisualTransformation(),
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done),
                keyboardActions = KeyboardActions(onDone = { if (text.isNotEmpty()) onSubmit(text) }),
                isError = wrong,
                modifier = Modifier.fillMaxWidth().padding(top = 8.dp),
                placeholder = { Text(stringResource(R.string.password_hint), fontSize = 13.sp) },
            )
            if (wrong) {
                Text(
                    stringResource(R.string.password_wrong),
                    Modifier.padding(top = 4.dp),
                    fontSize = 13.sp,
                    color = MaterialTheme.colorScheme.error,
                )
            }
            Row(Modifier.fillMaxWidth().padding(top = 8.dp), horizontalArrangement = Arrangement.End) {
                TextButton(onClick = onCancel) { Text(stringResource(R.string.cancel)) }
                TextButton(onClick = { if (text.isNotEmpty()) onSubmit(text) }, enabled = text.isNotEmpty()) {
                    Text(stringResource(R.string.open))
                }
            }
        }
    }
}

/** Go-to-page dialog with a numeric field and the page's label when it has one. */
@Composable
private fun GoToPageDialog(
    canvas: NativeCanvas,
    pageCount: Int,
    onGo: (Int) -> Unit,
    onClose: () -> Unit,
) {
    var text by remember { mutableStateOf("") }
    var label by remember { mutableStateOf("") }
    val n = text.toIntOrNull()
    LaunchedEffect(n, pageCount) {
        label = if (n != null && n in 1..pageCount) withContext(Dispatchers.IO) { canvas.pageLabel(n - 1) } else ""
    }
    Box(
        Modifier.fillMaxSize().background(Color(0x52000000))
            .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) { onClose() },
        contentAlignment = Alignment.Center,
    ) {
        Column(
            Modifier.width(300.dp).background(MaterialTheme.colorScheme.surface).padding(16.dp)
                .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) {},
        ) {
            Text(stringResource(R.string.go_to_page), fontSize = 16.sp, fontWeight = FontWeight.Medium)
            OutlinedTextField(
                value = text,
                onValueChange = { text = it.filter { c -> c.isDigit() }.take(9) },
                singleLine = true,
                modifier = Modifier.fillMaxWidth().padding(top = 8.dp),
                placeholder = { Text("1 – $pageCount", fontSize = 13.sp) },
            )
            if (label.isNotEmpty()) {
                Text(stringResource(R.string.page_label, label), fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
            Row(Modifier.fillMaxWidth().padding(top = 8.dp), horizontalArrangement = Arrangement.End) {
                TextButton(onClick = onClose) { Text(stringResource(R.string.close)) }
                TextButton(
                    onClick = { n?.let { if (it in 1..pageCount) onGo(it - 1) } },
                    enabled = n != null && n in 1..pageCount,
                ) { Text(stringResource(R.string.go)) }
            }
        }
    }
}

/** Thumbnails rendered on a dedicated thread and cached up to 16 MiB; visible items only. */
class PageThumbnails(private val canvas: NativeCanvas) {
    private val cache = object : android.util.LruCache<Int, android.graphics.Bitmap>(16 * 1024 * 1024) {
        override fun sizeOf(key: Int, value: android.graphics.Bitmap): Int = value.byteCount
    }
    private val loading = java.util.Collections.synchronizedSet(HashSet<Int>())
    private val executor = java.util.concurrent.Executors.newSingleThreadExecutor()
    private val mainHandler = android.os.Handler(android.os.Looper.getMainLooper())
    var version by mutableIntStateOf(0)
        private set

    /** The page's thumbnail 128 px wide, or null while it renders (it renders lazily, once). */
    fun get(page: Int): android.graphics.Bitmap? {
        cache.get(page)?.let { return it }
        if (!loading.add(page)) return null
        try {
            executor.execute {
                val arr = canvas.thumbnail(page, 128)
                if (arr.size >= 2) {
                    val w = arr[0]
                    val h = arr[1]
                    if (w > 0 && h > 0 && arr.size >= 2 + w * h) {
                        val px = IntArray(w * h) { arr[2 + it] }
                        val bmp = android.graphics.Bitmap.createBitmap(px, w, h, android.graphics.Bitmap.Config.ARGB_8888)
                        cache.put(page, bmp)
                    }
                }
                loading.remove(page)
                mainHandler.post { version++ }
            }
        } catch (_: Exception) {
            loading.remove(page)
        }
        return null
    }

    fun close() {
        executor.shutdownNow()
        cache.evictAll()
    }
}

private const val HIGHLIGHT_MAX_MATCHES = 100
private const val HIGHLIGHT_MAX_QUADS = 500

private data class SearchHit(
    val page: Int,
    val matchIndex: Int,
    val matchCount: Int,
    val snippet: String,
    val offset: Int,
    val length: Int,
)

/** Search field, result list and match navigation. */
@Composable
private fun SearchPanel(
    query: String,
    onQueryChange: (String) -> Unit,
    flags: Int,
    onFlagsChange: (Int) -> Unit,
    hits: List<SearchHit>,
    current: Int,
    hasMore: Boolean,
    onMore: () -> Unit,
    onPick: (Int) -> Unit,
    onPrev: () -> Unit,
    onNext: () -> Unit,
    onClose: () -> Unit,
    modifier: Modifier = Modifier,
) {
    Column(
        modifier.background(MaterialTheme.colorScheme.surface)
            // The panel covers the page: taps on its empty areas must not reach the canvas.
            .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) {}
            .padding(8.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            OutlinedTextField(
                value = query,
                onValueChange = onQueryChange,
                modifier = Modifier.weight(1f),
                singleLine = true,
                placeholder = { Text(stringResource(R.string.search_hint), fontSize = 14.sp) },
            )
            TextButton(onClick = onClose) { Text(stringResource(R.string.close)) }
        }
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            SearchToggle(
                label = "Aa",
                description = stringResource(R.string.search_match_case),
                checked = flags and 1 != 0,
                onToggle = { onFlagsChange(flags xor 1) },
            )
            SearchToggle(
                label = "abc",
                description = stringResource(R.string.search_whole_word),
                checked = flags and 4 != 0,
                onToggle = { onFlagsChange(flags xor 4) },
            )
            SearchToggle(
                label = "é",
                description = stringResource(R.string.search_diacritics),
                checked = flags and 2 != 0,
                onToggle = { onFlagsChange(flags xor 2) },
            )
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            TextButton(onClick = onPrev, enabled = hits.isNotEmpty()) { Text(stringResource(R.string.previous)) }
            TextButton(onClick = onNext, enabled = hits.isNotEmpty()) { Text(stringResource(R.string.next)) }
            Text(
                if (current >= 0) "${current + 1} / ${hits.size}" else "${hits.size}",
                Modifier.weight(1f).padding(horizontal = 4.dp),
                fontSize = 13.sp,
            )
            if (hasMore) TextButton(onClick = onMore) { Text(stringResource(R.string.search_more)) }
        }
        LazyColumn(Modifier.fillMaxWidth().weight(1f)) {
            itemsIndexed(hits) { i, hit ->
                Column(
                    Modifier.fillMaxWidth()
                        .background(if (i == current) MaterialTheme.colorScheme.primaryContainer else MaterialTheme.colorScheme.surface)
                        .clickable { onPick(i) }
                        .padding(vertical = 6.dp, horizontal = 4.dp),
                ) {
                    Text("p. ${hit.page + 1}", fontSize = 11.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    HighlightedSnippet(hit.snippet, hit.offset, hit.length)
                }
            }
        }
    }
}

/** A compact search option toggle with an accessible label (Aa: case, abc: whole words, é: diacritics). */
@Composable
private fun SearchToggle(label: String, description: String, checked: Boolean, onToggle: () -> Unit) {
    val cs = MaterialTheme.colorScheme
    Box(
        Modifier.height(40.dp)
            .semantics(mergeDescendants = true) { contentDescription = description }
            .toggleable(value = checked, role = Role.Checkbox, onValueChange = { onToggle() })
            .border(1.dp, if (checked) cs.primary else cs.outlineVariant, RoundedCornerShape(8.dp))
            .background(if (checked) cs.primaryContainer else cs.surface, RoundedCornerShape(8.dp))
            .padding(horizontal = 12.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            label,
            color = if (checked) cs.primary else cs.onSurface,
            fontSize = 15.sp,
            fontWeight = if (checked) FontWeight.Bold else FontWeight.Normal,
        )
    }
}

@Composable
private fun HighlightedSnippet(snippet: String, offset: Int, length: Int) {
    val accent = MaterialTheme.colorScheme.primary
    val annotated = remember(snippet, offset, length, accent) {
        val start = utf8CharIndex(snippet, offset)
        val end = maxOf(start, utf8CharIndex(snippet, offset + length))
        buildAnnotatedString {
            append(snippet.substring(0, start))
            withStyle(SpanStyle(fontWeight = FontWeight.Bold, color = accent)) {
                append(snippet.substring(start, end))
            }
            append(snippet.substring(end))
        }
    }
    Text(annotated, fontSize = 13.sp, maxLines = 3, overflow = TextOverflow.Ellipsis)
}

/** String index of a UTF-8 byte offset in s. */
private fun utf8CharIndex(s: String, byteIndex: Int): Int {
    var bytes = 0
    var i = 0
    while (i < s.length && bytes < byteIndex) {
        val c = s[i]
        val pair = Character.isHighSurrogate(c) && i + 1 < s.length
        val cp = if (pair) Character.toCodePoint(c, s[i + 1]) else c.code
        bytes += when {
            cp < 0x80 -> 1
            cp < 0x800 -> 2
            cp < 0x10000 -> 3
            else -> 4
        }
        i += if (pair) 2 else 1
    }
    return i
}

@Composable
private fun Message(text: String) {
    Box(Modifier.fillMaxSize().padding(24.dp), contentAlignment = Alignment.Center) {
        Text(text, Modifier.background(MaterialTheme.colorScheme.surface).padding(16.dp))
    }
}

/** Diagnostics for performance work; polled four times a second while shown. */
@Composable
private fun DeveloperOverlay(canvas: NativeCanvas) {
    var text by remember { mutableStateOf("") }
    LaunchedEffect(canvas) {
        val s = FloatArray(NativeCanvas.STATS_SIZE)
        var tick = 0
        while (true) {
            canvas.stats(s)
            text = buildString {
                appendLine("frame %.1f ms  p95 %.1f".format(s[0], s[1]))
                appendLine("interval p95 %.1f ms  jank %d/%d".format(s[2], s[4].toInt(), s[3].toInt()))
                appendLine("tiles %d  disk %d  %.0f MiB".format(s[5].toInt(), s[21].toInt(), s[6]))
                appendLine("queue %d  busy %d  done %d".format(s[7].toInt(), s[8].toInt(), s[9].toInt()))
                appendLine("render %.1f ms/tile  upload %.1f ms".format(s[10], s[11]))
                appendLine("pages %d  indexed %d  zoom %.2f  level %d".format(s[12].toInt(), s[19].toInt(), s[13], s[15].toInt()))
                appendLine("page %d / %d".format(s[14].toInt() + 1, canvas.pageCount))
                append("presents %d  full %d  settle %.0f ms".format(s[16].toInt(), s[17].toInt(), s[18]))
            }
            if (BuildConfig.DEBUG && tick++ % 8 == 0)
                android.util.Log.i("LaminaReader", "t$tick " + text.replace('\n', '|'))
            delay(250)
        }
    }
    Text(
        text,
        Modifier.background(Color(0xCC000000)).padding(8.dp),
        color = Color.White,
        fontFamily = FontFamily.Monospace,
        fontSize = 11.sp,
        lineHeight = 14.sp,
    )
}

private fun displayName(context: android.content.Context, uri: Uri): String {
    if (uri.scheme == "content") {
        try {
            context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
                if (c.moveToFirst()) return c.getString(0)
            }
        } catch (_: Exception) {
        }
    }
    return uri.lastPathSegment?.substringAfterLast('/') ?: ""
}

internal fun openDescriptor(context: android.content.Context, uri: Uri): ParcelFileDescriptor? =
    try {
        if (uri.scheme == "file") {
            ParcelFileDescriptor.open(File(requireNotNull(uri.path)), ParcelFileDescriptor.MODE_READ_ONLY)
        } else {
            context.contentResolver.openFileDescriptor(uri, "r")
        }
    } catch (e: Exception) {
        android.util.Log.w("LaminaReader", "cannot open $uri", e)
        null
    }

/** Disk tile cache keyed by the engine source hash so tiles from another rasterizer build are never reused. */
private fun tileCacheDir(context: android.content.Context): File {
    val root = File(context.cacheDir, "tiles")
    val current = File(root, BuildConfig.ENGINE_HASH)
    current.mkdirs()
    if (root.listFiles()?.any { it.name != current.name } == true) {
        Thread {
            root.listFiles()?.forEach { if (it.name != current.name) it.deleteRecursively() }
        }.apply { isDaemon = true }.start()
    }
    return current
}

/** GPU memory for tiles: smaller on 4 GB devices, to stay within the app's memory ceiling there. */
private fun tileCacheBytes(context: android.content.Context): Long {
    val am = context.getSystemService(android.app.ActivityManager::class.java) ?: return 0
    val info = android.app.ActivityManager.MemoryInfo().also { am.getMemoryInfo(it) }
    val mib = if (am.isLowRamDevice || info.totalMem <= (9L shl 29)) 48L else 192L  // 4.5 GiB
    return mib shl 20
}

/** Memory for cached rendered pages: the same threshold as the tile cache (32 MiB on the SHIELD). */
private fun pageCacheBytes(context: android.content.Context): Long {
    val am = context.getSystemService(android.app.ActivityManager::class.java) ?: return 0
    val info = android.app.ActivityManager.MemoryInfo().also { am.getMemoryInfo(it) }
    val mib = if (am.isLowRamDevice || info.totalMem <= (9L shl 29)) 32L else 64L  // 4.5 GiB
    return mib shl 20
}
