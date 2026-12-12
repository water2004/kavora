/*
 * SPDX-FileCopyrightText: Copyright (c) 2024-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.terrain.capture;

import it.unimi.dsi.fastutil.longs.Long2ObjectLinkedOpenHashMap;
import it.unimi.dsi.fastutil.longs.Long2ObjectOpenHashMap;
import net.minecraft.core.SectionPos;

import java.util.ArrayList;
import java.util.List;

/**
 * Coalesces the section results accepted by Sodium between scene updates.
 * Workers only acquire tokens. Sodium owns their output until updateWithResult
 * hands it to the render thread, which is also the consumer of this batch.
 * Never wait for capacity here or ask Sodium to mesh an accepted result again.
 */
public final class BlockDataQueue {
    private static final int MAX_PENDING_ITEMS = Math.max(16,
            Integer.getInteger("kavora.blockDataQueue.maxPendingItems", 512));
    private static final long MAX_PENDING_BYTES = Math.max(16L << 20,
            Long.getLong("kavora.blockDataQueue.maxPendingBytes", 128L << 20));

    public record CaptureToken(long queueGeneration, long chunkToken) {}
    public record QueuedCapture(SectionBlockData data, CaptureToken capture) {}

    // One short critical section covers token issuance, invalidation and ownership
    // transfer. No world lookups, native calls or worker waits under this lock.
    private static final Long2ObjectOpenHashMap<CaptureToken> tokens = new Long2ObjectOpenHashMap<>();
    private static final Long2ObjectLinkedOpenHashMap<ArrayList<QueuedCapture>> columns =
            new Long2ObjectLinkedOpenHashMap<>();
    private static long generation;
    private static long nextToken;
    private static int pendingItems;
    private static long pendingBytes;
    private static int coalesced;

    private BlockDataQueue() {}

    public static synchronized CaptureToken beginCapture(int cx, int cz) {
        long key = packChunkKey(cx, cz);
        CaptureToken token = tokens.get(key);
        if (token == null) {
            token = new CaptureToken(generation, ++nextToken);
            tokens.put(key, token);
        }
        return token;
    }

    public static synchronized boolean isCurrent(QueuedCapture queued) {
        SectionPos pos = queued.data().sectionPos();
        return queued.capture().equals(tokens.get(packChunkKey(pos.x(), pos.z())));
    }

    /**
     * Takes ownership on success, including when rejecting a stale result.
     * On overflow the caller still owns the result and must apply it directly
     * to the CPU terrain state. Even a single oversized section can make progress.
     */
    public static synchronized boolean tryStage(QueuedCapture queued) {
        if (!isCurrent(queued)) {
            releaseMeshData(queued.data());
            return true;
        }
        SectionBlockData data = queued.data();
        SectionPos pos = data.sectionPos();
        long key = packChunkKey(pos.x(), pos.z());
        ArrayList<QueuedCapture> sections = columns.get(key);
        if (sections != null) {
            // A column normally holds only a handful of visible vertical sections.
            for (int i = 0; i < sections.size(); i++) {
                if (sections.get(i).data().sectionPos().y() != pos.y()) continue;
                // Remove even if the replacement goes straight to the consumer.
                // Otherwise the older mesh would overwrite it at the next drain.
                discard(sections.remove(i));
                coalesced++;
                break;
            }
        }
        long bytes = estimateBytes(data);
        if (pendingItems >= MAX_PENDING_ITEMS || bytes > MAX_PENDING_BYTES - pendingBytes) {
            if (sections != null && sections.isEmpty()) columns.remove(key);
            return false;
        }
        if (sections == null) {
            sections = new ArrayList<>(4);
            columns.put(key, sections);
        }
        sections.add(queued);
        pendingItems++;
        pendingBytes += bytes;
        return true;
    }

    public static synchronized void markChunkUnloaded(int cx, int cz) {
        long key = packChunkKey(cx, cz);
        tokens.remove(key);
        var sections = columns.remove(key);
        if (sections != null) {
            for (int i = 0; i < sections.size(); i++) discard(sections.get(i));
        }
    }

    private static void discard(QueuedCapture queued) {
        pendingItems--;
        pendingBytes -= estimateBytes(queued.data());
        releaseMeshData(queued.data());
    }

    /**
     * This is a transfer of references, not a vertex upload. The actual merges
     * and native page installs have separate budgets in ChunkManager.
     */
    public static synchronized int drain(List<QueuedCapture> out) {
        int count = pendingItems;
        while (!columns.isEmpty()) {
            var sections = columns.removeFirst();
            for (int i = 0; i < sections.size(); i++) out.add(sections.get(i));
        }
        pendingItems = 0;
        pendingBytes = 0;
        return count;
    }

    public static synchronized void clear() {
        generation++;
        tokens.clear();
        while (!columns.isEmpty()) {
            var sections = columns.removeFirst();
            for (int i = 0; i < sections.size(); i++) releaseMeshData(sections.get(i).data());
        }
        pendingItems = 0;
        pendingBytes = 0;
        coalesced = 0;
    }

    public static synchronized int pendingCount() { return pendingItems; }
    public static synchronized long pendingBytes() { return pendingBytes; }

    public static synchronized int drainCoalesced() {
        int result = coalesced;
        coalesced = 0;
        return result;
    }

    static synchronized int trackedChunkCount() { return tokens.size(); }
    static int maxPendingItemsForTest() { return MAX_PENDING_ITEMS; }
    static long maxPendingBytesForTest() { return MAX_PENDING_BYTES; }

    private static long estimateBytes(SectionBlockData data) {
        long bytes = 128;
        if (data.opacityBitmap() != null) {
            bytes += (long) data.opacityBitmap().length * Long.BYTES;
        }
        if (data.lights() != null) {
            bytes += (long) data.lights().size() * 128L;
        }
        if (data.meshData() != null) {
            for (SectionMeshData.Surface surface : data.meshData().surfaces()) {
                bytes += 64;
                // Capacity, not payload: the pool rounds a buffer up to its size class,
                // and the bound exists to track the memory a pending section pins.
                bytes += surface.vertexBuffer().capacity();
            }
        }
        return Math.max(bytes, 1L);
    }

    private static void releaseMeshData(SectionBlockData data) {
        SectionMeshData mesh = data.meshData();
        if (mesh != null) {
            mesh.release();
        }
    }

    private static long packChunkKey(int cx, int cz) {
        return ((long) cx << 32) | (cz & 0xFFFFFFFFL);
    }
}
