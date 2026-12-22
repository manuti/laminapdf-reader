// SPDX-License-Identifier: MPL-2.0
// Copyright SECURE CODE METADYNAMICS SL
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

package com.laminapdf.reader

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

class CoverTest {
    @Test
    fun validCoverPixelsRejectsEmptyOversizedAndShortBuffers() {
        assertTrue(validCoverPixels(COVER_WIDTH, 100, 2 + COVER_WIDTH * 100))
        assertTrue(validCoverPixels(1, 1, 3))
        assertFalse(validCoverPixels(0, 100, 2))
        assertFalse(validCoverPixels(100, 0, 2))
        assertFalse(validCoverPixels(-1, 100, 2 + COVER_WIDTH * 100))
        assertFalse(validCoverPixels(COVER_WIDTH + 1, 10, huge(COVER_WIDTH + 1, 10)))
        assertFalse(validCoverPixels(COVER_WIDTH, COVER_MAX_HEIGHT + 1, huge(COVER_WIDTH, COVER_MAX_HEIGHT + 1)))
        assertFalse(validCoverPixels(COVER_WIDTH, 100, 2 + COVER_WIDTH * 100 - 1))
    }

    @Test
    fun singleFlightCoalescesConcurrentCallersAndRunsTaskOnce() {
        val pool = Executors.newSingleThreadExecutor()
        try {
            val calls = AtomicInteger()
            val start = CountDownLatch(1)
            val results = arrayOfNulls<Boolean>(4)
            val jobs = SingleFlight<String, Boolean>(pool)
            val threads = List(4) { i ->
                Thread {
                    start.await()
                    results[i] = jobs.run("book", 2_000) {
                        calls.incrementAndGet()
                        Thread.sleep(150)
                        true
                    }
                }.apply { start() }
            }
            start.countDown()
            for (t in threads) t.join(3_000)
            for (t in threads) assertFalse(t.isAlive)
            for (r in results) assertEquals(true, r)
            assertEquals(1, calls.get())
        } finally {
            pool.shutdownNow()
        }
    }

    @Test
    fun singleFlightFailureReturnsNullAndAllowsRetry() {
        val pool = Executors.newSingleThreadExecutor()
        try {
            val calls = AtomicInteger()
            val jobs = SingleFlight<String, Boolean>(pool)
            val failed = jobs.run("book", 1_000) {
                calls.incrementAndGet()
                throw IllegalStateException("damaged")
            }
            assertNull(failed)
            val ok = jobs.run("book", 1_000) {
                calls.incrementAndGet()
                true
            }
            assertEquals(true, ok)
            assertEquals(2, calls.get())
        } finally {
            pool.shutdownNow()
        }
    }

    @Test
    fun singleFlightTimeoutIsPlaceholderAndDoesNotDuplicateWork() {
        val pool = Executors.newSingleThreadExecutor()
        try {
            val calls = AtomicInteger()
            val release = CountDownLatch(1)
            val done = CountDownLatch(1)
            val jobs = SingleFlight<String, Boolean>(pool)
            val first = jobs.run("book", 30) {
                calls.incrementAndGet()
                release.await(2, TimeUnit.SECONDS)
                done.countDown()
                true
            }
            assertNull(first)  // timed out: the caller gets a placeholder
            // A second caller while the native call is still running waits on the same work, not a new one.
            val second = jobs.run("book", 30) {
                calls.incrementAndGet()
                true
            }
            assertNull(second)
            assertEquals(1, calls.get())
            release.countDown()
            assertTrue(done.await(2, TimeUnit.SECONDS))
        } finally {
            pool.shutdownNow()
        }
    }

    private fun huge(width: Int, height: Int): Int =
        if (width.toLong() * height.toLong() + 2 > Int.MAX_VALUE) Int.MAX_VALUE else 2 + width * height
}
