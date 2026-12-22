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
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.clickable
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.OutlinedTextField
import androidx.compose.foundation.isSystemInDarkTheme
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
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.runtime.mutableIntStateOf
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.compose.ui.viewinterop.AndroidView
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext

class MainActivity : ComponentActivity() {
    private var pending by mutableStateOf<Uri?>(null)

    /** Set by the viewer while it is shown: turns pages from keys. Returns true when the key was used. */
    var keyTurn: ((KeyEvent) -> Boolean)? = null

    /** The open document's canvas, for memory pressure. */
    var trimMemory: ((Int) -> Unit)? = null

    /** Set by the viewer: remembers where reading is (the process may end while the app is away). */
    var saveReading: (() -> Unit)? = null

    override fun onStop() {
        saveReading?.invoke()
        super.onStop()
    }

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

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        // Debug builds: create the app's own files folder, where test documents are copied with adb.
        if (BuildConfig.DEBUG) getExternalFilesDir(null)
        NativeCanvas.useFonts(this)
        pending = documentFrom(intent)
        val settings = ReaderSettings(this)
        val recents = Recents(this)
        val thumbnails = Thumbnails(this)
        setContent {
            ReaderTheme(dark = isSystemInDarkTheme() && !settings.epaper, epaper = settings.epaper) {
                var document by remember { mutableStateOf(pending) }
                var showSettings by remember { mutableStateOf(false) }
                LaunchedEffect(pending) { if (pending != null) document = pending }
                val doc = document
                when {
                    showSettings && doc == null -> {
                        BackHandler { showSettings = false }
                        EpaperSettings(settings, onClose = { showSettings = false })
                    }
                    doc == null && settings.epaper ->
                        EpaperLibrary(recents, thumbnails, onOpen = { document = it }, onSettings = { showSettings = true })
                    doc == null -> Library(recents, thumbnails, onOpen = { document = it }, onSettings = { showSettings = true })
                    // A document that arrives while another is open replaces it: a new viewer, the old one released.
                    else -> key(doc) {
                        Viewer(
                            doc, settings, recents, thumbnails,
                            onClose = { document = null; pending = null },
                            onReplace = { document = it; pending = null },
                        )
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
        if (intent.action == Intent.ACTION_VIEW) return intent.data?.also { Recents.keepAccess(this, it) }
        if (BuildConfig.DEBUG) {
            // Panel tuning trials: --ei preview_ms 40 --es fast_mode A2P
            Epaper.tuning = Epaper.Tuning(intent.getIntExtra("preview_ms", 0), intent.getStringExtra("fast_mode"))
            intent.getStringExtra("path")?.let { return Uri.fromFile(File(it)) }
        }
        return null
    }
}

@Composable
private fun Viewer(
    uri: Uri,
    settings: ReaderSettings,
    recents: Recents,
    thumbnails: Thumbnails,
    onClose: () -> Unit,
    onReplace: (Uri) -> Unit,
) {
    val context = LocalContext.current
    val activity = context as? MainActivity
    val density = context.resources.displayMetrics.density
    val canvas = remember { NativeCanvas(density, tileCacheBytes(context), pageCacheDir(context).path) }
    var status by remember { mutableStateOf<Int?>(null) }
    var openStartNs by remember { mutableStateOf(0L) }
    var password by remember { mutableStateOf<String?>(null) }
    var passwordWrong by remember { mutableStateOf(false) }
    var openAttempt by remember { mutableIntStateOf(0) }
    var contentShown by remember { mutableStateOf(false) }
    var loadPercent by remember { mutableIntStateOf(0) }
    var overlay by remember { mutableStateOf(BuildConfig.DEBUG && !settings.epaper) }
    var view by remember { mutableStateOf<CanvasView?>(null) }
    var page by remember { mutableIntStateOf(0) }
    var pageCount by remember { mutableIntStateOf(0) }
    var menu by remember { mutableStateOf(false) }
    var epaperSettings by remember { mutableStateOf(false) }
    val fileName = remember(uri) { displayName(context, uri) }
    // What the file asks for, for this document only, until the reader picks otherwise in the View menu.
    var fileRightToLeft by remember { mutableStateOf<Boolean?>(null) }
    var fileSpreads by remember { mutableStateOf<Int?>(null) }
    var docTitle by remember { mutableStateOf<String?>(null) }
    val title = docTitle ?: fileName
    val spreads = fileSpreads ?: settings.spreads
    val rightToLeft = fileRightToLeft ?: settings.rightToLeft
    // Size and modification time when opened; a different stamp on return opens the new version.
    var stamp by remember { mutableStateOf<Pair<Long, Long>?>(null) }
    var generation by remember { mutableIntStateOf(0) }
    var updated by remember { mutableStateOf(false) }
    val epaper = settings.epaper
    // Contents: the outline, read once the document is open, and the section being read while it shows.
    var outline by remember { mutableStateOf(Outline.EMPTY) }
    val tree = remember(outline) { OutlineTree(outline.items) }
    var contents by remember { mutableStateOf(false) }
    var section by remember { mutableIntStateOf(-1) }
    var hasLayers by remember { mutableStateOf(false) }
    var fingerprint by remember { mutableStateOf("") }
    fun saveReading() {
        if (fingerprint.isEmpty()) return
        val (p, y) = canvas.readingPoint()
        recents.read(fingerprint, p, y)
    }
    var layers by remember { mutableStateOf(false) }
    val wide = LocalConfiguration.current.screenWidthDp >= 840
    val ink = remember { InkController(canvas, settings) }
    var saveFailed by remember { mutableStateOf(false) }  // the edits could not be written into the file
    var leaving by remember { mutableStateOf(false) }     // ... and the reader asked to close the document
    /** Appends the edits to the file. False when it cannot be written (the reader is asked what to do). */
    fun saveInk(): Boolean {
        if (status != NativeCanvas.STATUS_OK || !ink.dirty) return true
        val ok = openDescriptor(context, uri, write = true)?.use { pfd ->
            (canvas.saveAppend(pfd.fd) == 0).also { if (it) stamp = fileStamp(pfd) }
        } ?: false
        if (!ok) {
            saveFailed = true
        } else {
            // Other bytes, another fingerprint: the recent entry follows, or the next opening would not know it.
            val now = canvas.fingerprint() ?: ""
            recents.moved(fingerprint, now, thumbnails)
            if (now.isNotEmpty()) fingerprint = now
        }
        return ok
    }
    fun close() {
        if (saveInk()) onClose() else leaving = true
    }  // expanded width: the sheet docks beside the page

    // Display settings go to the canvas whenever they change.
    LaunchedEffect(spreads, settings.horizontal, rightToLeft, epaper) {
        // Across scrolling is for the continuous screen; e-paper reads by pages.
        canvas.setLayout(settings.horizontal && !epaper, spreads, rightToLeft)
        page = canvas.currentPage
    }
    val dark = isSystemInDarkTheme() && !epaper
    LaunchedEffect(epaper, settings.fullRefreshEvery, settings.textDarkness, settings.paged, settings.turnWith, view, dark, settings.pageLook, settings.colorPanel) {
        canvas.setDisplay(
            epaper = epaper,
            fullRefreshEvery = settings.fullRefreshEvery,
            flash = Epaper.panel == null,  // the panel does full refreshes itself where it can
            textDarkness = if (epaper) settings.textDarkness.toFloat() else 0f,
            saturation = 1f,
            previewMs = Epaper.tuning.previewMs,
            background = canvasBackground(dark),
            // Pages take a look only when the reader asks for it, never from the theme; not on e-paper.
            night = !epaper && settings.pageLook == ReaderSettings.LOOK_NIGHT,
            paper = if (!epaper && settings.pageLook == ReaderSettings.LOOK_SEPIA) ReaderSettings.SEPIA_PAPER else 0,
            colorPanel = epaper && settings.colorPanel,
        )
        canvas.setPaged(epaper && settings.paged)
        canvas.setTapTurns(settings.turnWith != ReaderSettings.TURN_KEYS)
        view?.panel = if (epaper) Epaper.panel else null
        page = canvas.currentPage
    }
    // Opening reads the file off the main thread. A wrong password leaves the dialog open; a right one
    // replaces the document, so the same canvas serves every retry.
    LaunchedEffect(uri, generation, password, openAttempt) {
        openStartNs = System.nanoTime()
        contentShown = false
        loadPercent = 0
        val reopening = generation > 0
        val keep = if (reopening) canvas.readingPoint() else null
        // Opening reads the file: off the main thread.
        status = withContext(Dispatchers.IO) {
            openDescriptor(context, uri)?.use { pfd ->
                stamp = fileStamp(pfd)
                canvas.open(pfd.fd, password)
            } ?: -1
        }
        passwordWrong = status == NativeCanvas.STATUS_PASSWORD && password != null
        pageCount = canvas.pageCount
        page = canvas.currentPage
        if (status == NativeCanvas.STATUS_OK) {
            canvas.documentPrefs()?.let { p ->
                docTitle = p.title
                // The layout the file asks for applies when it is first opened, not over the reader's choice later.
                if (!reopening) {
                    if (p.rightToLeft) fileRightToLeft = true
                    // Two pages side by side only where they fit.
                    if (p.spreads != null && context.resources.configuration.screenWidthDp >= 600) fileSpreads = p.spreads
                }
            }
        }
        if (status == NativeCanvas.STATUS_OK && keep != null) {
            canvas.goTo(keep.first, keep.second)
            page = canvas.currentPage
            val now = canvas.fingerprint() ?: ""
            recents.moved(fingerprint, now, thumbnails)  // the place being read is kept
            fingerprint = now
            outline = withContext(Dispatchers.IO) { canvas.outline() }
            updated = true
        } else if (status == NativeCanvas.STATUS_OK) {
            // Back where reading stopped, found by the document's bytes (a moved or renamed copy resumes too).
            fingerprint = canvas.fingerprint() ?: ""
            val entry = recents.opened(uri, title.removeSuffix(".pdf").removeSuffix(".PDF"), pageCount, fingerprint, thumbnails)
            if (entry.page > 0 || entry.y > 0f) canvas.goTo(entry.page, entry.y)
            page = canvas.currentPage
            thumbnails.image(entry, (150 * density).toInt())  // drawn while the file is surely readable
            outline = withContext(Dispatchers.IO) { canvas.outline() }
        }
        hasLayers = status == NativeCanvas.STATUS_OK && canvas.layerRows().isNotEmpty()
        android.util.Log.i("LaminaReader", "open $uri: status $status, $pageCount pages, e-paper $epaper")
    }
    // A large page can take a long time to load and render: the canvas presents blank frames meanwhile, so
    // wait for a presented frame with a tile on the GPU (tiles_cached, presents) before hiding the
    // placeholder. pageCount is known as soon as the document is adopted, so it shows up right away.
    LaunchedEffect(status, pageCount, uri, generation) {
        if (status != NativeCanvas.STATUS_OK || pageCount <= 0) return@LaunchedEffect
        val s = FloatArray(NativeCanvas.STATS_SIZE)
        while (true) {
            canvas.stats(s)
            loadPercent = s[19].toInt()
            if (s[5] > 0f && s[16] > 0f) {
                contentShown = true
                android.util.Log.i("LaminaReader", "first tile: %.0f ms after open".format((System.nanoTime() - openStartNs) / 1_000_000.0))
                break
            }
            delay(200)
        }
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
    // Back in the app: if the file changed meanwhile, show the new version where reading was.
    val lifecycle = androidx.lifecycle.compose.LocalLifecycleOwner.current.lifecycle
    DisposableEffect(lifecycle) {
        val observer = androidx.lifecycle.LifecycleEventObserver { _, event ->
            if (event == androidx.lifecycle.Lifecycle.Event.ON_STOP) saveInk()
            // Edits not saved stay: a newer file does not replace them.
            if (event == androidx.lifecycle.Lifecycle.Event.ON_START && status == NativeCanvas.STATUS_OK && !ink.dirty) {
                val now = openDescriptor(context, uri)?.use { fileStamp(it) }
                if (now != null && stamp != null && now != stamp) generation++
            }
        }
        lifecycle.addObserver(observer)
        onDispose { lifecycle.removeObserver(observer) }
    }
    LaunchedEffect(updated) {
        if (updated) {
            delay(2500)
            updated = false
        }
    }
    DisposableEffect(Unit) {
        canvas.onPage = { page = it; saveReading() }
        activity?.saveReading = { saveReading() }
        canvas.onMenu = { if (epaper) menu = !menu }
        activity?.trimMemory = { canvas.trim(it) }
        onDispose {
            saveReading()
            saveInk()
            activity?.saveReading = null
            activity?.keyTurn = null
            activity?.trimMemory = null
            // Stop the render thread before the canvas goes.
            view?.release()
            view?.let { (it.parent as? android.view.ViewGroup)?.removeView(it) }
            canvas.release()
        }
    }
    // E-paper reading has no chrome: the system bars come back with a swipe from the edge.
    DisposableEffect(epaper, activity) {
        val window = activity?.window
        val controller = window?.let { WindowCompat.getInsetsController(it, it.decorView) }
        if (epaper && controller != null) {
            controller.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsetsCompat.Type.systemBars())
        }
        onDispose { controller?.show(WindowInsetsCompat.Type.systemBars()) }
    }
    // A hardware keyboard: arrows scroll, Space turns, Home and End, Ctrl with + - 0 zooms, Ctrl+Alt+N night.
    fun keyboard(e: KeyEvent): Boolean {
        val line = 48 * density
        val down = e.action == KeyEvent.ACTION_DOWN
        val handled = when (e.keyCode) {
            KeyEvent.KEYCODE_DPAD_DOWN -> { if (down) canvas.scroll(0f, line); true }
            KeyEvent.KEYCODE_DPAD_UP -> { if (down) canvas.scroll(0f, -line); true }
            KeyEvent.KEYCODE_DPAD_RIGHT -> { if (down) canvas.scroll(line, 0f); true }
            KeyEvent.KEYCODE_DPAD_LEFT -> { if (down) canvas.scroll(-line, 0f); true }
            KeyEvent.KEYCODE_SPACE -> { if (down) canvas.turn(if (e.isShiftPressed) -1 else 1); true }
            // Ctrl+Alt+N: night pages on or off.
            KeyEvent.KEYCODE_N -> (e.isCtrlPressed && e.isAltPressed).also {
                if (it && down) {
                    settings.pageLook =
                        if (settings.pageLook == ReaderSettings.LOOK_NIGHT) ReaderSettings.LOOK_NORMAL else ReaderSettings.LOOK_NIGHT
                }
            }
            // Ctrl+Z undo, Ctrl+Shift+Z or Ctrl+Y redo (ink).
            KeyEvent.KEYCODE_Z -> e.isCtrlPressed.also { if (it && down) { if (e.isShiftPressed) canvas.redo() else canvas.undo() } }
            KeyEvent.KEYCODE_Y -> e.isCtrlPressed.also { if (it && down) canvas.redo() }
            KeyEvent.KEYCODE_MOVE_HOME -> { if (down) canvas.goToPage(0); true }
            KeyEvent.KEYCODE_MOVE_END -> { if (down) canvas.goToPage(canvas.pageCount - 1); true }
            KeyEvent.KEYCODE_PLUS, KeyEvent.KEYCODE_EQUALS, KeyEvent.KEYCODE_NUMPAD_ADD ->
                e.isCtrlPressed.also { if (it && down) canvas.zoomBy(1.25f) }
            KeyEvent.KEYCODE_MINUS, KeyEvent.KEYCODE_NUMPAD_SUBTRACT ->
                e.isCtrlPressed.also { if (it && down) canvas.zoomBy(0.8f) }
            KeyEvent.KEYCODE_0 -> e.isCtrlPressed.also { if (it && down) canvas.fit() }
            else -> false
        }
        return handled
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
            delta != 0 || zoom > 0f || keyboard(e)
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
    val search = remember { SearchController(canvas, settings) }
    SearchEffects(search)
    val comments = remember { CommentsController(canvas) }
    CommentsEffects(comments)
    InkEffects(ink, canvas)
    LaunchedEffect(ink.active, settings.fingerDraws, view) {
        view?.inking = ink.active
        view?.fingerDraws = settings.fingerDraws
    }
    // Ink can be written in place only where the file may be changed; otherwise the reader is offered a copy.
    val copier = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/pdf")) { dest ->
        if (dest == null) return@rememberLauncherForActivityResult
        val ok = runCatching { context.contentResolver.openFileDescriptor(dest, "w") }.getOrNull()
            ?.use { canvas.saveCopy(it.fd) == 0 } ?: false
        if (ok) {
            Recents.keepAccess(context, dest)
            onReplace(dest)
        } else {
            ink.problem = R.string.ink_failed
        }
    }
    var link by remember { mutableStateOf<String?>(null) }
    DisposableEffect(canvas) {
        canvas.onLink = { link = canvas.takeLink() }
        canvas.onComment = { comments.tappedOnPage() }
        onDispose {
            canvas.onLink = null
            canvas.onComment = null
        }
    }
    if (!epaper && layers) LayersDialog(canvas, onClose = { layers = false })
    comments.shown?.let { if (!epaper) CommentDialog(it, onClose = { comments.closeShown() }) }
    link?.let { uri ->
        AlertDialog(
            modifier = Modifier.dialogEdge(),
            onDismissRequest = { link = null },
            title = { Text(stringResource(R.string.open_link)) },
            text = { Text(uri) },
            confirmButton = {
                TextButton(onClick = {
                    link = null
                    runCatching { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(uri))) }
                }) { Text(stringResource(R.string.open)) }
            },
            dismissButton = { TextButton(onClick = { link = null }) { Text(stringResource(R.string.cancel)) } },
        )
    }
    BackHandler {
        when {
            comments.shown != null -> { comments.closeShown(); if (epaper) canvas.refresh(full = true) }
            comments.open -> { comments.close(); if (epaper) { menu = false; canvas.refresh(full = true) } }
            search.open -> { search.close(); if (epaper) canvas.refresh(full = true) }
            layers -> { layers = false; if (epaper) { menu = false; canvas.refresh(full = true) } }
            epaperSettings -> { epaperSettings = false; canvas.refresh(full = true) }
            contents && (epaper || !wide) -> { contents = false; if (epaper) canvas.refresh(full = true) }
            ink.active -> { ink.close(); saveInk(); if (epaper) canvas.refresh(full = true) }
            menu -> closeMenu()
            else -> close()
        }
    }
    if (ink.problem != 0) {
        AlertDialog(
            modifier = Modifier.dialogEdge(),
            onDismissRequest = { ink.problem = 0 },
            text = { Text(stringResource(ink.problem)) },
            confirmButton = { TextButton(onClick = { ink.problem = 0 }) { Text(stringResource(R.string.close)) } },
        )
    }
    if (saveFailed) {
        AlertDialog(
            modifier = Modifier.dialogEdge(),
            onDismissRequest = { saveFailed = false; leaving = false },
            text = { Text(stringResource(R.string.ink_save_failed)) },
            confirmButton = {
                TextButton(onClick = {
                    saveFailed = false
                    leaving = false
                    copier.launch(fileName.removeSuffix(".pdf").removeSuffix(".PDF") + ".pdf")
                }) { Text(stringResource(R.string.save_copy)) }
            },
            dismissButton = {
                Row {
                    if (leaving) {
                        TextButton(onClick = { saveFailed = false; leaving = false; onClose() }) {
                            Text(stringResource(R.string.discard_ink))
                        }
                    }
                    TextButton(onClick = { saveFailed = false; leaving = false }) { Text(stringResource(R.string.cancel)) }
                }
            },
        )
    }

    Column(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.surface)) {
        if (!epaper) {
            ViewerTopBar(
                title = title,
                onBack = ::close,
                onContents = if (outline.items.isNotEmpty()) ({ contents = !contents }) else null,
                onSearch = { if (search.open) search.close() else search.open = true },
                onComments = {
                    if (comments.open) {
                        comments.close()
                    } else {
                        contents = false
                        comments.open()
                    }
                },
                onLayers = if (hasLayers) ({ layers = true }) else null,
                onPen = { if (ink.active) { ink.close(); saveInk() } else ink.open() },
                settings = settings,
                spreads = spreads,
                rightToLeft = rightToLeft,
                onSpreads = {
                    fileSpreads = null
                    settings.spreads = it
                },
                onRightToLeft = {
                    fileRightToLeft = null
                    settings.rightToLeft = it
                },
            )
        }
        if (ink.active) {
            InkBar(ink, settings, epaper, onDone = { ink.close(); saveInk(); if (epaper) canvas.refresh(full = true) })
            HorizontalDivider()
        }
        if (search.open) {
            SearchBar(search, settings, epaper)
            HorizontalDivider()
        }
        Row(Modifier.weight(1f)) {
            if (!epaper && wide && search.open && search.query.isNotBlank()) {
                SearchResults(search)
            } else if (!epaper && wide && comments.open) {
                CommentsList(comments)
            } else if (!epaper && wide && contents) {
                ContentsSheet(tree, section, ::pick)
            }
            Box(Modifier.weight(1f).fillMaxHeight()) {
                AndroidView(factory = { ctx -> CanvasView(ctx, canvas).also { view = it } }, modifier = Modifier.fillMaxSize())
                if (!epaper && !wide && contents) {
                    // Modal side sheet: a scrim over the page closes it.
                    Box(
                        Modifier.fillMaxSize().background(Color(0x52000000))
                            .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) { contents = false },
                    )
                    ContentsSheet(tree, section, ::pick)
                }
                if (!epaper && !wide && comments.open) {
                    Box(
                        Modifier.fillMaxSize().background(Color(0x52000000))
                            .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) { comments.close() },
                    )
                    CommentsList(comments, onPick = comments::pick)
                }
                when (status) {
                    null, NativeCanvas.STATUS_OK -> {}
                    NativeCanvas.STATUS_PASSWORD -> Unit  // the dialog below asks for the password
                    else -> Message(stringResource(R.string.open_failed))
                }
                if (status == NativeCanvas.STATUS_PASSWORD) {
                    PasswordDialog(
                        wrong = passwordWrong,
                        onSubmit = { password = it; openAttempt++ },
                        onCancel = onClose,
                    )
                }
                // Large pages render blank frames while their first tiles load: show progress until one is on screen.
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
                if (updated) {
                    Text(
                        stringResource(R.string.document_updated),
                        Modifier.align(Alignment.BottomCenter).padding(bottom = 48.dp)
                            .background(MaterialTheme.colorScheme.inverseSurface, RoundedCornerShape(8.dp))
                            .padding(horizontal = 16.dp, vertical = 10.dp),
                        color = MaterialTheme.colorScheme.inverseOnSurface,
                    )
                }
                if (epaper && settings.showPageNumber && pageCount > 0 && !menu) {
                    EpaperPageNumber(page, pageCount, Modifier.align(Alignment.BottomEnd))
                }
                if (epaper && menu) {
                    EpaperMenu(
                        title = title,
                        page = page,
                        count = pageCount,
                        darkness = settings.textDarkness,
                        onClose = ::closeMenu,
                        onLibrary = ::close,
                        onGoToPage = { canvas.goToPage(it) },
                        onFit = { canvas.fit() },
                        onDarkness = { settings.textDarkness = (settings.textDarkness + 1) % 4 },
                        onRefresh = { canvas.refresh(full = true) },
                        onSettings = { epaperSettings = true },
                        onContents = if (outline.items.isNotEmpty()) ({ contents = true }) else null,
                        onSearch = { search.open = true; closeMenu() },
                        onLayers = if (hasLayers) ({ layers = true }) else null,
                        onComments = { comments.open(); closeMenu() },
                        onPen = { ink.open(); closeMenu() },
                    )
                }
                if (BuildConfig.DEBUG && !menu && !contents) {
                    Column(Modifier.align(Alignment.TopEnd).safeDrawingPadding().padding(8.dp), horizontalAlignment = Alignment.End) {
                        TextButton(onClick = { overlay = !overlay }) { Text(stringResource(R.string.overlay)) }
                        if (overlay) DeveloperOverlay(canvas)
                    }
                }
                if (epaper && contents) {
                    EpaperContents(tree, section, ::pick, onClose = { contents = false; canvas.refresh(full = true) })
                }
                if (epaper && comments.open) {
                    EpaperComments(comments, onClose = { comments.close(); menu = false; canvas.refresh(full = true) })
                }
                if (epaper && !comments.open) {
                    comments.shown?.let { EpaperComment(it, onClose = { comments.closeShown(); canvas.refresh(full = true) }) }
                }
                if (epaper && layers) {
                    EpaperLayers(canvas, onClose = { layers = false; menu = false; canvas.refresh(full = true) })
                }
                if (epaperSettings) {
                    EpaperSettings(settings, onClose = { epaperSettings = false; menu = false; canvas.refresh(full = true) })
                }
            }
        }
    }
}

/** Top app bar: back to the library, the title, and the contents button when the document has an outline. */
@Composable
private fun ViewerTopBar(
    title: String,
    onBack: () -> Unit,
    onContents: (() -> Unit)?,
    onSearch: () -> Unit,
    onComments: () -> Unit,
    onLayers: (() -> Unit)?,
    onPen: () -> Unit,
    settings: ReaderSettings,
    spreads: Int,
    rightToLeft: Boolean,
    onSpreads: (Int) -> Unit,
    onRightToLeft: (Boolean) -> Unit,
) {
    Row(
        Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surface).statusBarsPadding().height(56.dp),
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
        if (onContents != null) TextButton(onClick = onContents) { Text(stringResource(R.string.contents), fontSize = 16.sp) }
        TextButton(onClick = onSearch) { Text(stringResource(R.string.search), fontSize = 16.sp) }
        TextButton(onClick = onComments) { Text(stringResource(R.string.comments), fontSize = 16.sp) }
        TextButton(onClick = onPen) { Text(stringResource(R.string.pen), fontSize = 16.sp) }
        ViewMenu(settings, spreads, rightToLeft, onSpreads, onRightToLeft, onLayers)
    }
}

/** How pages are laid out: one or two pages, down or across, and the reading direction. */
@Composable
private fun ViewMenu(
    settings: ReaderSettings,
    spreads: Int,
    rightToLeft: Boolean,
    onSpreads: (Int) -> Unit,
    onRightToLeft: (Boolean) -> Unit,
    onLayers: (() -> Unit)?,
) {
    var open by remember { mutableStateOf(false) }
    Box {
        TextButton(onClick = { open = true }) { Text(stringResource(R.string.view), fontSize = 16.sp) }
        DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
            @Composable
            fun item(label: Int, checked: Boolean, onClick: () -> Unit) = DropdownMenuItem(
                text = { Text((if (checked) "✓  " else "     ") + stringResource(label), fontSize = 16.sp) },
                onClick = {
                    onClick()
                    open = false
                },
            )
            item(R.string.one_page, spreads == ReaderSettings.SPREADS_NONE) { onSpreads(ReaderSettings.SPREADS_NONE) }
            item(R.string.two_pages, spreads == ReaderSettings.SPREADS_PAIRS) { onSpreads(ReaderSettings.SPREADS_PAIRS) }
            item(R.string.two_pages_cover, spreads == ReaderSettings.SPREADS_COVER) { onSpreads(ReaderSettings.SPREADS_COVER) }
            HorizontalDivider()
            item(R.string.scroll_down, !settings.horizontal) { settings.horizontal = false }
            item(R.string.scroll_across, settings.horizontal) { settings.horizontal = true }
            HorizontalDivider()
            item(R.string.right_to_left, rightToLeft) { onRightToLeft(!rightToLeft) }
            HorizontalDivider()
            item(R.string.pages_normal, settings.pageLook == ReaderSettings.LOOK_NORMAL) { settings.pageLook = ReaderSettings.LOOK_NORMAL }
            item(R.string.pages_sepia, settings.pageLook == ReaderSettings.LOOK_SEPIA) { settings.pageLook = ReaderSettings.LOOK_SEPIA }
            item(R.string.pages_night, settings.pageLook == ReaderSettings.LOOK_NIGHT) { settings.pageLook = ReaderSettings.LOOK_NIGHT }
            if (onLayers != null) {
                HorizontalDivider()
                DropdownMenuItem(
                    text = { Text("     " + stringResource(R.string.layers) + "…", fontSize = 16.sp) },
                    onClick = {
                        open = false
                        onLayers()
                    },
                )
            }
        }
    }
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
                appendLine("tiles %d  %.0f MiB".format(s[5].toInt(), s[6]))
                appendLine("queue %d  busy %d  done %d".format(s[7].toInt(), s[8].toInt(), s[9].toInt()))
                appendLine("render %.1f ms/tile  upload %.1f ms".format(s[10], s[11]))
                appendLine("pages %d  zoom %.2f  level %d".format(s[12].toInt(), s[13], s[15].toInt()))
                appendLine("page %d / %d".format(s[14].toInt() + 1, canvas.pageCount))
                append("presents %d  full %d  settle %.0f ms".format(s[16].toInt(), s[17].toInt(), s[18]))
            }
            if (BuildConfig.DEBUG && tick++ % 8 == 0) android.util.Log.i("LaminaReader", text.replace('\n', '|'))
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

/** Size and modification time of an open file (null when the provider gives a stream without them). */
internal fun fileStamp(pfd: ParcelFileDescriptor): Pair<Long, Long>? =
    try {
        val st = android.system.Os.fstat(pfd.fileDescriptor)
        if (st.st_size > 0) Pair(st.st_size, st.st_mtime) else null
    } catch (_: Exception) {
        null
    }

/** write: open for reading and writing too (in place, never truncated), to save ink into the file. */
internal fun openDescriptor(context: android.content.Context, uri: Uri, write: Boolean = false): ParcelFileDescriptor? =
    try {
        if (uri.scheme == "file") {
            val mode = if (write) ParcelFileDescriptor.MODE_READ_WRITE else ParcelFileDescriptor.MODE_READ_ONLY
            ParcelFileDescriptor.open(File(requireNotNull(uri.path)), mode)
        } else {
            context.contentResolver.openFileDescriptor(uri, if (write) "rw" else "r")
        }
    } catch (e: Exception) {
        android.util.Log.w("LaminaReader", "cannot open $uri", e)
        null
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

/** Disk tile cache keyed by the engine source hash so tiles from another rasterizer build are never reused. */
private fun pageCacheDir(context: android.content.Context): File {
    val root = File(context.cacheDir, "pages")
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
