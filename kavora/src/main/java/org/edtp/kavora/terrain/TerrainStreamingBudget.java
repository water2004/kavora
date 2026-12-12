/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Kavora contributors
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.terrain;

/**
 * Pace terrain work by real scene submissions. The old two waves of workers
 * per frame at 60 Hz define the target rate. Slow frames get proportionally
 * more slots, but a pause cannot build up a debt to repay in a single frame.
 */
final class TerrainStreamingBudget {
    static final long PERIOD_NS = 1_000_000_000L / 60;
    private static final int MAX_PERIODS = 4;
    private static final long BASE_INSTALL_NS = 2_000_000L;
    private static final long BASE_UPLOAD_BYTES = 8L << 20;

    private final int baseColumns;
    private final int maxPending;
    private final int maxInstalled;
    private final long installOverrideNs;
    private long lastStartNs = Long.MIN_VALUE;
    private long elapsedNs = PERIOD_NS;
    private long clockNs;

    TerrainStreamingBudget(int workers) {
        this(workers, Integer.getInteger("kavora.chunk.maxPendingBuilds", 32),
                Integer.getInteger("kavora.chunk.maxInstalledColumnsPerFrame", 32),
                Long.getLong("kavora.chunk.installBudgetNs", 0L));
    }

    TerrainStreamingBudget(int workers, int maxPending, int maxInstalled, long installOverrideNs) {
        baseColumns = Math.clamp(2L * workers, 2, 8);
        this.maxPending = Math.clamp(maxPending, 2, baseColumns * MAX_PERIODS);
        this.maxInstalled = Math.clamp(maxInstalled, 1, baseColumns * MAX_PERIODS);
        this.installOverrideNs = installOverrideNs;
    }

    void beginFrame(long nowNs) {
        long interval = lastStartNs == Long.MIN_VALUE ? PERIOD_NS : nowNs - lastStartNs;
        lastStartNs = nowNs;
        elapsedNs = Math.clamp(interval, PERIOD_NS, MAX_PERIODS * PERIOD_NS);
        clockNs += elapsedNs;
    }

    void reset() {
        lastStartNs = Long.MIN_VALUE;
        elapsedNs = PERIOD_NS;
        clockNs = 0;
    }

    // Separate from the scene frame index used by terrain light hysteresis.
    long settleTick() { return clockNs / PERIOD_NS; }

    int buildSlots() {
        return Math.min(maxPending, (int) (baseColumns * elapsedNs / PERIOD_NS));
    }

    int installColumns() { return Math.min(maxInstalled, buildSlots()); }
    int maxPending() { return maxPending; }
    int batchSize() { return Math.min(baseColumns, installColumns()); }

    long installNs() {
        if (installOverrideNs > 0) return Math.max(250_000L, installOverrideNs);
        // Allow up to twice the normal CPU time even at the slowest cadence.
        return Math.min(2 * BASE_INSTALL_NS, BASE_INSTALL_NS * elapsedNs / PERIOD_NS);
    }

    long uploadBytes() {
        return BASE_UPLOAD_BYTES * elapsedNs / PERIOD_NS;
    }

    int unloadColumns(int base) {
        return (int) Math.min(Integer.MAX_VALUE, base * elapsedNs / PERIOD_NS);
    }
}
