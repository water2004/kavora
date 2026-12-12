/*
 * SPDX-FileCopyrightText: Copyright (c) 2024-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.terrain.capture;

import org.edtp.kavora.terrain.ChunkManager;
import org.edtp.kavora.light.LightEntry;
import org.edtp.kavora.sdk.HardcodedVertex;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;
import net.minecraft.core.SectionPos;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class BlockDataQueueTest {

    @BeforeEach
    @AfterEach
    void clearQueue() {
        BlockDataQueue.clear();
    }

    private static boolean stage(SectionBlockData data, BlockDataQueue.CaptureToken token) {
        return BlockDataQueue.tryStage(new BlockDataQueue.QueuedCapture(data, token));
    }

    @Test
    void chunkUnloadRejectsQueuedAndLateFinishingOldCaptures() {
        int cx = 7;
        int cz = -3;
        SectionBlockData data = emptyCapture(cx, 2, cz);
        BlockDataQueue.CaptureToken oldCapture = BlockDataQueue.beginCapture(cx, cz);

        stage(data, oldCapture);
        BlockDataQueue.markChunkUnloaded(cx, cz);
        assertEquals(0, BlockDataQueue.trackedChunkCount());
        stage(data, oldCapture);

        List<BlockDataQueue.QueuedCapture> drained = new ArrayList<>();
        assertEquals(0, BlockDataQueue.drain(drained));
        assertEquals(0, drained.size());
        assertEquals(0, BlockDataQueue.pendingCount());
        assertEquals(0, BlockDataQueue.pendingBytes());

        BlockDataQueue.CaptureToken reloadedCapture = BlockDataQueue.beginCapture(cx, cz);
        assertNotEquals(oldCapture.chunkToken(), reloadedCapture.chunkToken());
        stage(data, reloadedCapture);
        assertEquals(1, BlockDataQueue.drain(drained));
        assertEquals(List.of(data), drained.stream().map(BlockDataQueue.QueuedCapture::data).toList());
    }

    @Test
    void chunkUnloadInvalidationIsIsolatedAndReleasesQueueAccounting() {
        SectionBlockData unloaded = emptyCapture(4, 1, 6);
        SectionBlockData retained = emptyCapture(-8, 2, 3);
        BlockDataQueue.CaptureToken unloadedCapture = BlockDataQueue.beginCapture(4, 6);
        BlockDataQueue.CaptureToken retainedCapture = BlockDataQueue.beginCapture(-8, 3);

        stage(unloaded, unloadedCapture);
        stage(retained, retainedCapture);
        BlockDataQueue.markChunkUnloaded(4, 6);

        List<BlockDataQueue.QueuedCapture> drained = new ArrayList<>();
        assertEquals(1, BlockDataQueue.drain(drained));
        assertEquals(List.of(retained),
                drained.stream().map(BlockDataQueue.QueuedCapture::data).toList());
        assertEquals(0, BlockDataQueue.pendingCount());
        assertEquals(0, BlockDataQueue.pendingBytes());
    }

    @Test
    void unloadedCoordinatesAreEvictedAndFreshCapturesDoNotReuseTokens() {
        BlockDataQueue.CaptureToken liveCapture = BlockDataQueue.beginCapture(-40, 25);
        Set<Long> issuedTokens = new HashSet<>();
        assertTrue(issuedTokens.add(liveCapture.chunkToken()));

        for (int i = 0; i < 10_000; i++) {
            int cx = 10_000 + i;
            int cz = -20_000 - i;
            BlockDataQueue.CaptureToken capture = BlockDataQueue.beginCapture(cx, cz);
            assertTrue(issuedTokens.add(capture.chunkToken()));
            BlockDataQueue.markChunkUnloaded(cx, cz);
        }

        assertEquals(1, BlockDataQueue.trackedChunkCount(),
                "Unloaded coordinates must not accumulate token state");
        assertEquals(liveCapture, BlockDataQueue.beginCapture(-40, 25));

        BlockDataQueue.CaptureToken oldCapture = BlockDataQueue.beginCapture(77, -88);
        assertTrue(issuedTokens.add(oldCapture.chunkToken()));
        BlockDataQueue.markChunkUnloaded(77, -88);
        BlockDataQueue.CaptureToken freshCapture = BlockDataQueue.beginCapture(77, -88);

        assertTrue(issuedTokens.add(freshCapture.chunkToken()));
        assertNotEquals(oldCapture.chunkToken(), freshCapture.chunkToken(),
                "A reloaded coordinate must not reuse an earlier incarnation token");
        assertEquals(2, BlockDataQueue.trackedChunkCount());

        BlockDataQueue.clear();
        BlockDataQueue.CaptureToken nextWorldCapture = BlockDataQueue.beginCapture(77, -88);
        assertTrue(issuedTokens.add(nextWorldCapture.chunkToken()));
        assertNotEquals(freshCapture.chunkToken(), nextWorldCapture.chunkToken(),
                "Incarnation tokens must remain unique across world clears");
        assertEquals(1, BlockDataQueue.trackedChunkCount());
    }

    @Test
    void drainedCaptureRemainsInvalidatedAcrossDeferredProcessing() {
        int cx = 12;
        int cz = -19;
        SectionBlockData oldData = emptyCapture(cx, 4, cz);
        BlockDataQueue.CaptureToken oldCapture = BlockDataQueue.beginCapture(cx, cz);
        stage(oldData, oldCapture);

        List<BlockDataQueue.QueuedCapture> pending = new ArrayList<>();
        assertEquals(1, BlockDataQueue.drain(pending));
        assertTrue(BlockDataQueue.isCurrent(pending.getFirst()));

        BlockDataQueue.markChunkUnloaded(cx, cz);
        BlockDataQueue.CaptureToken replacement = BlockDataQueue.beginCapture(cx, cz);

        assertNotEquals(oldCapture.chunkToken(), replacement.chunkToken());
        assertFalse(BlockDataQueue.isCurrent(pending.getFirst()),
                "A drained capture must not survive unload/reload while pending");
    }

    @Test
    void concurrentEnqueuesKeepPendingAccountingExact() throws Exception {
        int producerCount = 8;
        int capturesPerProducer = 50;
        ExecutorService executor = Executors.newFixedThreadPool(producerCount);
        CountDownLatch start = new CountDownLatch(1);
        List<Future<?>> futures = new ArrayList<>();
        try {
            for (int producer = 0; producer < producerCount; producer++) {
                int cx = producer;
                futures.add(executor.submit(() -> {
                    start.await();
                    var capture = BlockDataQueue.beginCapture(cx, -5);
                    for (int i = 0; i < capturesPerProducer; i++) {
                        assertTrue(stage(emptyCapture(cx, i, -5), capture));
                    }
                    return null;
                }));
            }
            start.countDown();
            for (Future<?> future : futures) future.get(5, TimeUnit.SECONDS);

            int expected = producerCount * capturesPerProducer;
            assertEquals(expected, BlockDataQueue.pendingCount());
            assertEquals(expected * 128L, BlockDataQueue.pendingBytes());

            List<BlockDataQueue.QueuedCapture> drained = new ArrayList<>();
            while (BlockDataQueue.pendingCount() > 0) {
                BlockDataQueue.drain(drained);
            }
            assertEquals(expected, drained.size());
            assertEquals(0, BlockDataQueue.pendingCount());
            assertEquals(0, BlockDataQueue.pendingBytes());
        } finally {
            executor.shutdownNow();
        }
    }

    @Test
    void concurrentUnloadChurnDoesNotRetainChunkTokens() throws Exception {
        int workerCount = 8;
        int chunksPerWorker = 1_000;
        ExecutorService executor = Executors.newFixedThreadPool(workerCount);
        CountDownLatch start = new CountDownLatch(1);
        List<Future<?>> futures = new ArrayList<>();
        try {
            for (int worker = 0; worker < workerCount; worker++) {
                int workerIndex = worker;
                futures.add(executor.submit(() -> {
                    start.await();
                    for (int i = 0; i < chunksPerWorker; i++) {
                        int cx = workerIndex * chunksPerWorker + i;
                        int cz = -cx - 1;
                        BlockDataQueue.beginCapture(cx, cz);
                        BlockDataQueue.markChunkUnloaded(cx, cz);
                    }
                    return null;
                }));
            }
            start.countDown();
            for (Future<?> future : futures) future.get(10, TimeUnit.SECONDS);
            assertEquals(0, BlockDataQueue.trackedChunkCount());
        } finally {
            executor.shutdownNow();
        }
    }

    @Test
    void repeatedRebuildsKeepOnlyTheLastAcceptedResultForEachHeight() {
        var token = BlockDataQueue.beginCapture(-7, 5);
        var first = meshCapture(-7, -1, 5);
        var second = meshCapture(-7, 0, 5);
        var latest = meshCapture(-7, -1, 5);
        assertTrue(stage(first, token));
        long bytes = BlockDataQueue.pendingBytes();
        assertTrue(stage(second, token));
        for (int i = 0; i < 1_000; i++) assertTrue(stage(emptyCapture(-7, -1, 5), token));
        assertTrue(stage(latest, token));
        assertThrows(IllegalStateException.class, first.meshData()::surfaces);
        assertEquals(2, BlockDataQueue.pendingCount());
        assertEquals(2 * bytes, BlockDataQueue.pendingBytes());
        assertEquals(1_001, BlockDataQueue.drainCoalesced());
        assertEquals(0, BlockDataQueue.drainCoalesced());

        var drained = new ArrayList<BlockDataQueue.QueuedCapture>();
        assertEquals(2, BlockDataQueue.drain(drained));
        assertEquals(Set.of(latest, second), new HashSet<>(drained.stream()
                .map(BlockDataQueue.QueuedCapture::data).toList()));
        for (var capture : drained) capture.data().meshData().release();
    }

    @Test
    void fullBatchTransfersOverflowToCallerAndStillAcceptsReplacements() {
        int capacity = BlockDataQueue.maxPendingItemsForTest();
        for (int i = 0; i < capacity; i++) {
            assertTrue(stage(emptyCapture(i, 0, -i), BlockDataQueue.beginCapture(i, -i)));
        }
        var incoming = meshCapture(-1, 0, 0);
        assertFalse(stage(incoming, BlockDataQueue.beginCapture(-1, 0)));
        assertEquals(capacity, BlockDataQueue.pendingCount());
        assertEquals(128L * capacity, BlockDataQueue.pendingBytes());
        incoming.meshData().release(); // Direct consumption still owns this reference.

        var replacement = emptyCapture(0, 0, 0);
        assertTrue(stage(replacement, BlockDataQueue.beginCapture(0, 0)));
        var drained = new ArrayList<BlockDataQueue.QueuedCapture>();
        assertEquals(capacity, BlockDataQueue.drain(drained));
        assertTrue(drained.stream().anyMatch(q -> q.data() == replacement));
        assertEquals(0L, BlockDataQueue.pendingBytes());
    }

    @Test
    void oversizedReplacementCannotBeOverwrittenByAnOlderStagedResult() {
        var token = BlockDataQueue.beginCapture(1, 2);
        long limit = BlockDataQueue.maxPendingBytesForTest();
        var older = meshCapture(1, 0, 2);
        assertTrue(stage(older, token));
        assertTrue(stage(captureOfBytes(1, 1, 2, limit / 2), token));
        assertFalse(stage(captureOfBytes(1, 0, 2, limit), token));
        assertThrows(IllegalStateException.class, older.meshData()::surfaces);
        assertEquals(limit / 2, BlockDataQueue.pendingBytes());
        var drained = new ArrayList<BlockDataQueue.QueuedCapture>();
        assertEquals(1, BlockDataQueue.drain(drained));
        assertEquals(1, drained.getFirst().data().sectionPos().y());
        assertFalse(stage(captureOfBytes(1, 0, 2, limit + 128), token));
        assertEquals(0, BlockDataQueue.pendingCount());
        assertEquals(0, BlockDataQueue.pendingBytes());
    }

    @Test
    void rapidTravelReleasesUnloadedBuffersBeforeTheNextDrain() {
        var persistent = meshCapture(0, 0, 0);
        assertTrue(stage(persistent, BlockDataQueue.beginCapture(0, 0)));
        long bytes = BlockDataQueue.pendingBytes();
        for (int i = 1; i <= 2048; i++) {
            var token = BlockDataQueue.beginCapture(i, 1);
            var old = meshCapture(i, 0, 1);
            assertTrue(stage(old, token));
            assertTrue(stage(emptyCapture(i, 1, 1), token));
            BlockDataQueue.markChunkUnloaded(i, 1);
            assertThrows(IllegalStateException.class, old.meshData()::surfaces);
            assertEquals(1, BlockDataQueue.pendingCount());
            assertEquals(bytes, BlockDataQueue.pendingBytes());
        }
        var nearby = emptyCapture(2049, 1, 1);
        assertTrue(stage(nearby, BlockDataQueue.beginCapture(2049, 1)));
        var drained = new ArrayList<BlockDataQueue.QueuedCapture>();
        assertEquals(2, BlockDataQueue.drain(drained));
        assertTrue(drained.stream().anyMatch(q -> q.data() == nearby));
        persistent.meshData().release();
    }

    @Test
    void worldChangeReleasesPendingAndRejectsLateOutputWithoutDisturbingNewWorld() {
        var old = BlockDataQueue.beginCapture(0, 0);
        var pending = meshCapture(0, 1, 0);
        assertTrue(stage(pending, old));
        BlockDataQueue.clear();
        assertThrows(IllegalStateException.class, pending.meshData()::surfaces);
        var fresh = BlockDataQueue.beginCapture(0, 0);
        var live = meshCapture(0, 1, 0);
        assertTrue(stage(live, fresh));
        var late = meshCapture(0, 1, 0);
        assertTrue(stage(late, old));
        assertThrows(IllegalStateException.class, late.meshData()::surfaces);
        assertEquals(1, BlockDataQueue.pendingCount());
        live.meshData().surfaces();
        BlockDataQueue.markChunkUnloaded(0, 0);
        assertThrows(IllegalStateException.class, live.meshData()::surfaces);
    }

    private static SectionBlockData meshCapture(int cx, int sy, int cz) {
        ByteBuffer vertices = ByteBuffer.allocate(4 * SectionMeshData.VERTEX_STRIDE)
                .order(ByteOrder.LITTLE_ENDIAN);
        SectionMeshData meshData = new SectionMeshData(List.of(new SectionMeshData.Surface(
                ChunkManager.CAT_SOLID, "solid", vertices, 4, 6, true)));
        return new SectionBlockData(
                SectionPos.of(cx, sy, cz), meshData, List.of(),
                0, 0, 0, 0, 0, 0, null);
    }

    private static SectionBlockData emptyCapture(int cx, int sy, int cz) {
        return new SectionBlockData(
                SectionPos.of(cx, sy, cz), null, List.of(),
                0, 0, 0, 0, 0, 0, null);
    }

    /**
     * A capture whose byte estimate is exactly {@code bytes} (a multiple of
     * 128): the queue charges 128 bytes per light entry, and nCopies is a
     * constant-size view, so a byte-bound queue costs no real memory.
     */
    private static SectionBlockData captureOfBytes(int cx, int sy, int cz, long bytes) {
        return new SectionBlockData(
                SectionPos.of(cx, sy, cz), null,
                Collections.<LightEntry>nCopies((int) (bytes / 128) - 1, null),
                0, 0, 0, 0, 0, 0, null);
    }
}
