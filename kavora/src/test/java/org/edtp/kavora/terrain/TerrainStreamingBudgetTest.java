/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Kavora contributors
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.terrain;

import org.junit.jupiter.api.Test;

import static org.edtp.kavora.terrain.TerrainStreamingBudget.PERIOD_NS;
import static org.junit.jupiter.api.Assertions.assertEquals;

class TerrainStreamingBudgetTest {
    @Test
    void equivalentElapsedTimeGivesTheSameOpportunityToStream() {
        for (int periods : new int[]{1, 2, 3, 4}) {
            var budget = new TerrainStreamingBudget(4, 32, 32, 0);
            budget.beginFrame(0);
            int columns = 0;
            long bytes = 0;
            for (int i = periods; i <= 60; i += periods) {
                budget.beginFrame(i * PERIOD_NS);
                columns += budget.installColumns();
                bytes += budget.uploadBytes();
            }
            assertEquals(480, columns);
            assertEquals(480L << 20, bytes);
            assertEquals(61L, budget.settleTick());
        }
    }

    @Test
    void pausedFramesDoNotAccumulateWorkAndWorldClearResetsTheClock() {
        var budget = new TerrainStreamingBudget(4, 32, 32, 0);
        budget.beginFrame(0);
        budget.beginFrame(60_000_000_000L);
        assertEquals(32, budget.buildSlots());
        assertEquals(4_000_000L, budget.installNs());
        assertEquals(32L << 20, budget.uploadBytes());
        assertEquals(8, budget.batchSize());
        budget.beginFrame(60_000_000_000L + PERIOD_NS / 2);
        assertEquals(8, budget.buildSlots());
        assertEquals(2_000_000L, budget.installNs());
        budget.reset();
        assertEquals(0, budget.settleTick());
        budget.beginFrame(120_000_000_000L);
        assertEquals(8, budget.buildSlots());
    }

    @Test
    void explicitLimitsStillBoundMergesAndInstalls() {
        var budget = new TerrainStreamingBudget(4, 6, 3, 750_000L);
        budget.beginFrame(0);
        budget.beginFrame(4 * PERIOD_NS);
        assertEquals(6, budget.buildSlots());
        assertEquals(3, budget.installColumns());
        assertEquals(750_000L, budget.installNs());
    }
}
