// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import android.util.Log
import android.util.LruCache
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.concurrent.CompletableFuture
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executor
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

/** A recently opened document: its identity, where to reopen it, its name and its progress. */
data class Recent(
    val fingerprint: String,
    val uri: String,
    val name: String,
    val pageCount: Int,
    val lastOpened: Long,
    val coverPath: String,
)

/** The library: recent documents in SharedPreferences("recents") as JSON, newest first, at most [MAX]. */
class RecentsStore(context: Context) {
    private val prefs = context.getSharedPreferences("recents", Context.MODE_PRIVATE)
    private val coverDir = File(context.filesDir, "covers")

    /** The recent documents, newest first. */
    var items by mutableStateOf<List<Recent>>(emptyList())
        private set

    init {
        items = read()
    }

    /** Adds or moves a document to the front; past [MAX] the oldest leaves and its cover is deleted. */
    fun record(recent: Recent) {
        val kept = items.filter { it.fingerprint != recent.fingerprint }.toMutableList()
        kept.add(0, recent)
        while (kept.size > MAX) {
            val dropped = kept.removeAt(kept.size - 1)
            if (dropped.coverPath.isNotEmpty()) File(dropped.coverPath).delete()
        }
        write(kept)
    }

    /** Removes a document from the library with its cover. */
    fun remove(fingerprint: String) {
        val entry = items.firstOrNull { it.fingerprint == fingerprint } ?: return
        if (entry.coverPath.isNotEmpty()) File(entry.coverPath).delete()
        Covers.evict(fingerprint)
        write(items.filter { it.fingerprint != fingerprint })
    }

    /** Where the covers of this app live. */
    fun coverDir(): File = coverDir

    private fun read(): List<Recent> {
        val text = prefs.getString("items", null) ?: return emptyList()
        val out = ArrayList<Recent>()
        try {
            val array = JSONArray(text)
            for (i in 0 until array.length()) {
                val o = array.optJSONObject(i) ?: continue
                val fingerprint = o.optString("fingerprint", "")
                val uri = o.optString("uri", "")
                if (fingerprint.isEmpty() || uri.isEmpty()) continue
                out += Recent(
                    fingerprint = fingerprint,
                    uri = uri,
                    name = o.optString("name", ""),
                    pageCount = o.optInt("pageCount", 0),
                    lastOpened = o.optLong("lastOpened", 0L),
                    coverPath = o.optString("coverPath", ""),
                )
            }
        } catch (_: Exception) {
            return emptyList()  // damaged JSON: an empty library rather than a crash
        }
        return out.sortedByDescending { it.lastOpened }.take(MAX)
    }

    private fun write(list: List<Recent>) {
        val array = JSONArray()
        for (r in list) {
            array.put(
                JSONObject()
                    .put("fingerprint", r.fingerprint)
                    .put("uri", r.uri)
                    .put("name", r.name)
                    .put("pageCount", r.pageCount)
                    .put("lastOpened", r.lastOpened)
                    .put("coverPath", r.coverPath),
            )
        }
        prefs.edit().putString("items", array.toString()).apply()
        items = list
    }

    companion object {
        const val MAX = 20
    }
}

internal const val COVER_WIDTH = 256
internal const val COVER_MAX_HEIGHT = 1024

/** Checks the [width] x [height] thumbnail and pixel buffer returned for a cover; rejects empty/oversized pages. */
internal fun validCoverPixels(width: Int, height: Int, bufferSize: Int): Boolean {
    if (width <= 0 || height <= 0 || width > COVER_WIDTH || height > COVER_MAX_HEIGHT) return false
    if (width.toLong() * height.toLong() > COVER_WIDTH.toLong() * COVER_MAX_HEIGHT) return false
    return bufferSize >= 2 + width * height
}

/**
 * Runs [task] at most once at a time per [key]; concurrent callers wait for the same result instead of
 * invoking the (non-cancellable) native work again. Returns null when the task fails or times out; the task
 * itself keeps running on [executor] until it finishes.
 */
internal class SingleFlight<K : Any, T : Any>(private val executor: Executor) {
    private val inFlight = ConcurrentHashMap<K, CompletableFuture<T>>()

    fun run(key: K, timeoutMs: Long, task: () -> T): T? {
        val mine = CompletableFuture<T>()
        val existing = inFlight.putIfAbsent(key, mine)
        val future = existing ?: mine
        if (existing == null) {
            try {
                executor.execute {
                    try {
                        future.complete(task())
                    } catch (_: Throwable) {
                        future.completeExceptionally(IllegalStateException("single-flight task failed"))
                    } finally {
                        inFlight.remove(key, future)
                    }
                }
            } catch (t: Throwable) {
                inFlight.remove(key, future)
                future.completeExceptionally(t)
            }
        }
        return try {
            future.get(timeoutMs, TimeUnit.MILLISECONDS)
        } catch (_: Throwable) {
            null  // timeout or failure: the library shows a placeholder
        }
    }
}

/** Covers of the recent documents: page 0 rendered by our engine (never platform PdfRenderer), cached as JPEG. */
object Covers {
    private const val TAG = "LaminaReader"
    private const val TIMEOUT_MS = 15_000L
    private val cache = object : LruCache<String, Bitmap>(8 * 1024 * 1024) {
        override fun sizeOf(key: String, value: Bitmap): Int = value.byteCount
    }
    // The engine render is a blocking native call that cannot be cancelled: one at a time, off the caller's
    // thread, with one in-flight task per fingerprint.
    private val executor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "lamina-cover").apply { isDaemon = true }
    }
    private val jobs = SingleFlight<String, Boolean>(executor)

    fun path(context: Context, fingerprint: String): File = File(File(context.filesDir, "covers"), "$fingerprint.jpg")

    /** Renders the cover if there is none yet. Off the main thread; false when it fails or times out. */
    fun render(context: Context, uri: Uri, fingerprint: String): Boolean {
        val file = path(context, fingerprint)
        if (file.exists() && file.length() > 0) return true
        val start = System.nanoTime()
        val ok = jobs.run(fingerprint, TIMEOUT_MS) {
            renderNow(context.applicationContext, uri, fingerprint, file)
        } ?: false
        val ms = (System.nanoTime() - start) / 1_000_000
        if (ok) Log.i(TAG, "cover ${fingerprint.take(8)}: rendered in $ms ms")
        else Log.w(TAG, "cover ${fingerprint.take(8)}: failed or timed out after $ms ms")
        return ok
    }

    private fun renderNow(context: Context, uri: Uri, fingerprint: String, file: File): Boolean {
        try {
            val pfd = openDescriptor(context, uri) ?: return false
            val pixels = try {
                NativeCanvas.coverThumbnail(pfd.fd, COVER_WIDTH)
            } finally {
                try {
                    pfd.close()
                } catch (_: Throwable) {
                }
            }
            if (pixels.size < 2) return false
            val width = pixels[0]
            val height = pixels[1]
            if (!validCoverPixels(width, height, pixels.size)) {
                Log.w(TAG, "cover ${fingerprint.take(8)}: invalid thumbnail ${width}x${height}")
                return false
            }
            val bitmap = Bitmap.createBitmap(pixels, 2, width, width, height, Bitmap.Config.ARGB_8888)
            try {
                file.parentFile?.mkdirs()
                val tmp = File(file.parentFile, ".${file.name}.tmp")
                try {
                    tmp.outputStream().use { out ->
                        if (!bitmap.compress(Bitmap.CompressFormat.JPEG, 80, out)) return false
                    }
                    if (!tmp.renameTo(file)) return false
                } finally {
                    tmp.delete()
                }
            } finally {
                bitmap.recycle()
            }
            return file.exists() && file.length() > 0
        } catch (t: Throwable) {
            file.delete()
            Log.w(TAG, "cover ${fingerprint.take(8)}: render failed: $t")
            return false  // damaged or encrypted: the library shows a placeholder instead
        }
    }

    /** The cached cover, decoded (call off the main thread); null when the document has none. */
    fun load(context: Context, fingerprint: String): Bitmap? {
        cache.get(fingerprint)?.let { return it }
        val file = path(context, fingerprint)
        if (!file.exists()) return null
        val bitmap = BitmapFactory.decodeFile(file.absolutePath) ?: return null
        cache.put(fingerprint, bitmap)
        return bitmap
    }

    fun evict(fingerprint: String) {
        cache.remove(fingerprint)
    }
}
