/*
 * SPDX-FileCopyrightText: Copyright (c) 2024-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.terrain;

import org.edtp.kavora.terrain.capture.SectionMeshData;
import org.edtp.kavora.texture.BlockTextureManager;
import org.edtp.kavora.sdk.InstanceCategoryBit;
import org.edtp.kavora.sdk.RemixAPI;
import org.edtp.kavora.asset.KavoraInstance;
import org.edtp.kavora.asset.KavoraMesh;
import org.edtp.kavora.asset.KavoraMeshSurface;
import org.junit.jupiter.api.Test;

import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotSame;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertNull;

import org.edtp.kavora.terrain.TerrainAssetRetirementQueue;
import org.edtp.kavora.terrain.TerrainState;

class ChunkManagerMeshInstallTest {

    @Test
    void stagingPublishesACompleteGroupOfColumnsAndReleasesTheirAccounting() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            Object a = readyEmptyColumn(manager, 1, 2), b = readyEmptyColumn(manager, 2, 2);
            Object c = readyEmptyColumn(manager, 3, 2);
            invoke(manager, "installReadyMeshes",
                    new Class<?>[]{RemixAPI.class, long.class}, null, Long.MAX_VALUE);
            assertTrue(booleanField(a, "hasPublishedState"));
            assertTrue(booleanField(b, "hasPublishedState"));
            assertTrue(booleanField(c, "hasPublishedState"));
            assertTrue(pages(manager, "stagedNearInstalls").isEmpty());
            assertEquals(0, atomicInteger(manager, "pendingResults").get());
            assertEquals(0, atomicLong(manager, "pendingMeshBytes").get());
        } finally { manager.destroy(); }
    }

    @Test
    void expiredInstallBudgetDefersTheCompleteBatchUntilTheNextPass() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            Object first = readyEmptyColumn(manager, 1, 2);
            Object second = readyEmptyColumn(manager, 2, 2);
            invoke(manager, "installReadyMeshes",
                    new Class<?>[]{RemixAPI.class, long.class}, null, Long.MIN_VALUE);

            assertFalse(booleanField(first, "hasPublishedState"));
            assertFalse(booleanField(second, "hasPublishedState"));
            assertEquals(2, pages(manager, "stagedNearInstalls").size());

            invoke(manager, "installReadyMeshes",
                    new Class<?>[]{RemixAPI.class, long.class}, null, Long.MAX_VALUE);

            assertTrue(booleanField(first, "hasPublishedState"));
            assertTrue(booleanField(second, "hasPublishedState"));
            assertTrue(pages(manager, "stagedNearInstalls").isEmpty());
            assertEquals(0, atomicInteger(manager, "pendingResults").get());
            assertEquals(0, atomicLong(manager, "pendingMeshBytes").get());
        } finally {
            manager.destroy();
        }
    }

    @Test
    void failedBatchActivationRollsBackItsAlreadyActivatedColumns() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        TrackingInstance first = new TrackingInstance(false), second = new TrackingInstance(true);
        try {
            Object a = newCursor(newDetachedResult(0)), b = newCursor(newDetachedResult(0));
            addPage(a, first, ChunkManager.CAT_SOLID, 0x20);
            addPage(b, second, ChunkManager.CAT_SOLID, 0x40);
            set(a, "staged", true); set(b, "staged", true);
            pages(manager, "stagedNearInstalls").addAll(List.of(a, b));
            org.junit.jupiter.api.Assertions.assertThrows(java.lang.reflect.InvocationTargetException.class,
                    () -> invoke(manager, "activateNearBatch", new Class<?>[]{RemixAPI.class}, new Object[]{null}));
            assertEquals(0, intField(a, "nextActivation"));
            assertEquals(0x20 | InstanceCategoryBit.HIDDEN, first.categoryFlags);
            assertTrue(booleanField(a, "abortRequested"));
            assertTrue(booleanField(b, "abortRequested"));
        } finally {
            first.destroy(); second.destroy(); manager.destroy();
        }
    }

    @Test
    void oneInstallPassPublishesMultipleCompletedColumnsWithoutNativeWork() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            Object firstOwner = readyEmptyColumn(manager, 1, 2);
            Object secondOwner = readyEmptyColumn(manager, 2, 2);
            Object thirdOwner = readyEmptyColumn(manager, 3, 2);

            invoke(manager, "installReadyMeshes",
                    new Class<?>[]{RemixAPI.class, long.class}, null, Long.MAX_VALUE);

            assertTrue(booleanField(firstOwner, "hasPublishedState"));
            assertTrue(booleanField(secondOwner, "hasPublishedState"));
            assertTrue(booleanField(thirdOwner, "hasPublishedState"));
            assertFalse(booleanField(firstOwner, "buildInFlight"));
            assertFalse(booleanField(secondOwner, "buildInFlight"));
            assertFalse(booleanField(thirdOwner, "buildInFlight"));
            assertEquals(0, atomicInteger(manager, "pendingResults").get());
            assertTrue(queue(manager, "readyQueue").isEmpty());
        } finally {
            manager.destroy();
        }
    }

    @Test
    void rollbackHidesActivatedPrefixInReverseAndPreservesProgress() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        TrackingInstance first = new TrackingInstance(false);
        TrackingInstance second = new TrackingInstance(false);
        try {
            Object cursor = newCursor(newDetachedResult(0));
            addPage(cursor, first, ChunkManager.CAT_SOLID, 0x20);
            addPage(cursor, second, ChunkManager.CAT_CUTOUT, 0x40);
            set(cursor, "staged", true);
            set(cursor, "nextActivation", 2);

            assertTrue(rollbackOne(manager, cursor));
            assertEquals(1, intField(cursor, "nextActivation"));
            assertEquals(0, first.drawCalls);
            assertEquals(1, second.drawCalls);
            assertEquals(0x40 | InstanceCategoryBit.HIDDEN, second.categoryFlags);

            assertTrue(rollbackOne(manager, cursor));
            assertEquals(0, intField(cursor, "nextActivation"));
            assertEquals(1, first.drawCalls);
            assertEquals(0x20 | InstanceCategoryBit.HIDDEN, first.categoryFlags);
            assertFalse(rollbackOne(manager, cursor));
        } finally {
            first.destroy();
            second.destroy();
            manager.destroy();
        }
    }

    @Test
    void failedRollbackKeepsActivationOwnedByCursor() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        TrackingInstance instance = new TrackingInstance(true);
        try {
            Object cursor = newCursor(newDetachedResult(0));
            addPage(cursor, instance, ChunkManager.CAT_SOLID, 0x80);
            set(cursor, "staged", true);
            set(cursor, "nextActivation", 1);

            assertTrue(rollbackOne(manager, cursor));
            assertEquals(1, intField(cursor, "nextActivation"),
                    "Progress must advance only after the native hide succeeds");
            assertTrue(booleanField(cursor, "rollbackFailed"));
            assertEquals(0x80 | InstanceCategoryBit.HIDDEN, instance.categoryFlags);
        } finally {
            instance.destroy();
            manager.destroy();
        }
    }

    @Test
    void staleResultRequiresExactOwnerGenerationAndEpochAcrossReload() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            TerrainState terrain = terrain(manager);
            terrain.addSection(7, 3, -9, 1, "first load");

            Object firstOwner = markColumnDirty(manager, 7, -9, 1 << ChunkManager.CAT_SOLID);
            int firstGeneration = intField(firstOwner, "generation");
            int currentEpoch = intField(manager, "epoch");
            Object firstResult = newResult(firstOwner, firstGeneration,
                    1 << ChunkManager.CAT_SOLID, new int[ChunkManager.CAT_COUNT],
                    currentEpoch, 0);
            assertFalse(isStale(manager, firstResult));

            markColumnDirty(manager, 7, -9, 1 << ChunkManager.CAT_CUTOUT);
            assertTrue(isStale(manager, firstResult),
                    "A newer capture of the same column must invalidate the old generation");

            Object currentFirstResult = newResult(firstOwner, intField(firstOwner, "generation"),
                    1 << ChunkManager.CAT_CUTOUT, new int[ChunkManager.CAT_COUNT],
                    currentEpoch, 0);
            assertFalse(isStale(manager, currentFirstResult));

            invoke(manager, "removeColumnDeferred", new Class<?>[]{int.class, int.class}, 7, -9);
            terrain.addSection(7, 3, -9, 2, "second load");
            Object secondOwner = markColumnDirty(manager, 7, -9,
                    1 << ChunkManager.CAT_TRANSLUCENT);
            assertNotSame(firstOwner, secondOwner);
            assertTrue(isStale(manager, currentFirstResult),
                    "A result must not attach to a reloaded column with the same coordinates");

            Object secondResult = newResult(secondOwner, intField(secondOwner, "generation"),
                    1 << ChunkManager.CAT_TRANSLUCENT, new int[ChunkManager.CAT_COUNT],
                    currentEpoch, 0);
            assertFalse(isStale(manager, secondResult));

            set(manager, "epoch", currentEpoch + 1);
            assertTrue(isStale(manager, secondResult),
                    "World/reload epoch changes must invalidate every outstanding result");
        } finally {
            manager.destroy();
        }
    }

    @Test
    void categoryReplacementPreservesUnchangedPageIdentities() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            Object owner = markColumnDirty(manager, 2, 5, 1 << ChunkManager.CAT_CUTOUT);
            int[] ownerFingerprints = (int[]) field(owner, "categoryFingerprints");
            int[] originalFingerprints = {11, 22, 33, 44};
            System.arraycopy(originalFingerprints, 0, ownerFingerprints, 0,
                    originalFingerprints.length);
            set(owner, "dirtyMask", 0);
            set(owner, "buildInFlight", true);

            TrackingInstance solid = new TrackingInstance(false);
            TrackingInstance replacedCutout = new TrackingInstance(false);
            TrackingInstance translucent = new TrackingInstance(false);
            TrackingInstance replacementCutout = new TrackingInstance(false);
            List<Object> activePages = pages(owner, "activePages");
            activePages.add(newInstalledPage(solid, ChunkManager.CAT_SOLID, 0));
            activePages.add(newInstalledPage(replacedCutout, ChunkManager.CAT_CUTOUT, 0));
            activePages.add(newInstalledPage(translucent, ChunkManager.CAT_TRANSLUCENT, 0));

            int[] resultFingerprints = {101, 202, 303, 404};
            long accountedBytes = 4096;
            Object result = newResult(owner, intField(owner, "generation"),
                    1 << ChunkManager.CAT_CUTOUT, resultFingerprints,
                    intField(manager, "epoch"), accountedBytes);
            Object cursor = newCursor(result);
            addPage(cursor, replacementCutout, ChunkManager.CAT_CUTOUT, 0);
            atomicLong(manager, "pendingMeshBytes").set(accountedBytes);

            invoke(manager, "finishInstall", new Class<?>[]{nested("MeshInstallCursor")}, cursor);

            assertEquals(3, activePages.size());
            assertSame(solid, pageInstance(activePages.get(0)));
            assertSame(translucent, pageInstance(activePages.get(1)));
            assertSame(replacementCutout, pageInstance(activePages.get(2)));
            assertArrayEquals(new int[]{11, 202, 33, 44}, ownerFingerprints,
                    "Only categories present in the build result may advance fingerprints");
            assertTrue(booleanField(owner, "hasPublishedState"));
            assertFalse(booleanField(owner, "buildInFlight"));
            assertEquals(0, atomicLong(manager, "pendingMeshBytes").get());
            assertEquals(1, retirementQueue(manager).pendingRetirements(),
                    "Only the replaced category page should enter retirement");
        } finally {
            manager.destroy();
        }
    }

    @Test
    void abortedInstallRestoresDirtyMaskAndBalancesByteAccounting() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        TrackingMesh uninstalledMesh = new TrackingMesh();
        try {
            terrain(manager).addSection(-2, 1, 4, 1, "live");
            int categoryMask = (1 << ChunkManager.CAT_SOLID)
                    | (1 << ChunkManager.CAT_OVERLAY);
            Object owner = markColumnDirty(manager, -2, 4, categoryMask);
            set(owner, "dirtyMask", 0);
            set(owner, "buildInFlight", true);

            long accountedBytes = 8192;
            Object result = newResult(owner, intField(owner, "generation"), categoryMask,
                    new int[ChunkManager.CAT_COUNT], intField(manager, "epoch"),
                    accountedBytes);
            set(result, "pages", new BlockMeshBuilder.MeshPage[]{
                    new BlockMeshBuilder.MeshPage(ChunkManager.CAT_SOLID, uninstalledMesh)
            });
            Object cursor = newCursor(result);
            TrackingInstance staged = new TrackingInstance(false);
            addPage(cursor, staged, ChunkManager.CAT_OVERLAY, 0);
            atomicLong(manager, "pendingMeshBytes").set(accountedBytes);

            invoke(manager, "abortInstall", new Class<?>[]{nested("MeshInstallCursor")}, cursor);

            assertEquals(categoryMask, intField(owner, "dirtyMask"));
            assertFalse(booleanField(owner, "buildInFlight"));
            assertEquals(0, atomicLong(manager, "pendingMeshBytes").get());
            assertEquals(1, uninstalledMesh.disposeCalls);
            assertEquals(1, retirementQueue(manager).pendingRetirements());
        } finally {
            uninstalledMesh.destroy();
            manager.destroy();
        }
    }

    @Test
    void completeColumnDoesNotWaitForAnUnrelatedWorker() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        Object slow = null;
        try {
            readyEmptyColumn(manager, 3, 0);
            slow = queue(manager, "readyQueue").element();
            set(slow, "complete", false);
            Object ready = readyEmptyColumn(manager, 1, 0);
            invoke(manager, "installReadyMeshes", new Class<?>[]{RemixAPI.class, long.class},
                    null, Long.MAX_VALUE);
            assertTrue(booleanField(ready, "hasPublishedState"));
            assertEquals(1, atomicInteger(manager, "pendingResults").get());
        } finally {
            if (slow != null) set(slow, "complete", true);
            manager.destroy();
        }
    }

    @Test
    void deferredActivationSharesTheNextFramesColumnBudget() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            var budget = (TerrainStreamingBudget) field(manager, "streaming");
            readyEmptyColumn(manager, 0, 0);
            readyEmptyColumn(manager, -1, 0);
            invoke(manager, "installReadyMeshes", new Class<?>[]{RemixAPI.class, long.class},
                    null, Long.MIN_VALUE);
            // Invalidating one deferred column must not delay its surviving
            // neighbour or make that neighbour invisible to the frame cap.
            invoke(manager, "removeColumnDeferred", new Class<?>[]{int.class, int.class}, -1, 0);
            for (int i = 1; i <= budget.installColumns(); i++) readyEmptyColumn(manager, i, 0);
            invoke(manager, "installReadyMeshes", new Class<?>[]{RemixAPI.class, long.class},
                    null, Long.MAX_VALUE);
            assertEquals(1, atomicInteger(manager, "pendingResults").get());
            assertTrue(pages(manager, "stagedNearInstalls").isEmpty());
        } finally { manager.destroy(); }
    }

    @Test
    void slowFramesPublishMultipleBoundedTransactions() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            var budget = (TerrainStreamingBudget) field(manager, "streaming");
            budget.beginFrame(0);
            budget.beginFrame(4 * TerrainStreamingBudget.PERIOD_NS);
            int count = budget.installColumns();
            assertTrue(count > budget.batchSize());
            for (int i = 0; i < count; i++) readyEmptyColumn(manager, i, -1);
            invoke(manager, "installReadyMeshes", new Class<?>[]{RemixAPI.class, long.class},
                    null, Long.MAX_VALUE);
            assertEquals(0, atomicInteger(manager, "pendingResults").get());
            assertTrue(pages(manager, "stagedNearInstalls").isEmpty());
            assertEquals(0, atomicLong(manager, "pendingMeshBytes").get());
        } finally { manager.destroy(); }
    }

    @Test
    void newlyAvailableSlotsServeCurrentCameraBeforeDistantColumns() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            var budget = (TerrainStreamingBudget) field(manager, "streaming");
            budget.beginFrame(0);
            int slots = budget.buildSlots();
            for (int i = 0; i <= slots; i++) {
                terrain(manager).addSection(i, 0, -2, 1, "live");
                markColumnDirty(manager, i, -2, 1 << ChunkManager.CAT_SOLID);
            }
            for (int i = 1; i <= 4; i++) budget.beginFrame(i * TerrainStreamingBudget.PERIOD_NS);
            invoke(manager, "submitDirtyBuilds",
                    new Class<?>[]{BlockTextureManager.class, int.class, int.class}, null, slots, -2);
            int expectedX = slots;
            for (Object result : queue(manager, "readyQueue")) {
                assertEquals(expectedX--, intField(field(result, "owner"), "cx"));
            }
            assertEquals(0, expectedX);
        } finally { manager.destroy(); }
    }

    @Test
    void unloadReleasesCpuMeshAndInvalidatesMergeBeforeNativeRetirement() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            var old = new SectionMeshData(List.of());
            terrain(manager).addSection(2, 1, -4, 1, old);
            var owner = markColumnDirty(manager, 2, -4, 1 << ChunkManager.CAT_SOLID);
            set(owner, "hasPublishedState", true);
            var oldResult = newResult(owner, intField(owner, "generation"), 1,
                    new int[ChunkManager.CAT_COUNT], intField(manager, "epoch"), 0);
            assertFalse(isStale(manager, oldResult));
            invoke(manager, "removeColumnDeferred", new Class<?>[]{int.class, int.class}, 2, -4);
            assertNull(terrain(manager).findColumn(2, -4));
            assertThrows(IllegalStateException.class, old::surfaces);
            assertTrue(booleanField(owner, "pendingRemoval"));
            terrain(manager).addSection(2, 1, -4, 2, "reloaded");
            var reload = markColumnDirty(manager, 2, -4, 1 << ChunkManager.CAT_CUTOUT);
            assertTrue(isStale(manager, oldResult));
            assertFalse(booleanField(reload, "pendingRemoval"));
            assertEquals(BlockMeshBuilder.ALL_CATEGORY_MASK, intField(reload, "dirtyMask"));
        } finally { manager.destroy(); }
    }

    @Test
    void pendingRemovalIsCountedOnceAcrossCancellationAndRetirement() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            var owner = markColumnDirty(manager, 3, 4, 1 << ChunkManager.CAT_SOLID);
            var page = new KavoraInstance(new KavoraMesh(new KavoraMeshSurface[0]) {
                @Override public long estimatedNativeBytes() { return 4096; }
            });
            pages(owner, "activePages").add(newInstalledPage(page, ChunkManager.CAT_SOLID, 0));
            set(manager, "retainedPageCount", 1);
            for (int i = 0; i < 2; i++) {
                invoke(manager, "removeColumnDeferred", new Class<?>[]{int.class, int.class}, 3, 4);
                assertEquals(4096, longField(manager, "pendingRemovalBytes"));
            }
            markColumnDirty(manager, 3, 4, 1 << ChunkManager.CAT_SOLID);
            assertEquals(0, longField(manager, "pendingRemovalBytes"));
            invoke(manager, "removeColumnDeferred", new Class<?>[]{int.class, int.class}, 3, 4);
            invoke(manager, "drainColumnRemovals", new Class<?>[]{long.class}, Long.MAX_VALUE);
            assertEquals(0, longField(manager, "pendingRemovalBytes"));
            var queue = (TerrainAssetRetirementQueue) field(manager, "retirementQueue");
            assertEquals(4096, queue.pendingRetirementBytes());
            assertEquals(0, intField(manager, "retainedPageCount"));
        } finally { manager.destroy(); }
    }

    @Test
    void freshSectionStreamingSettlesWhileReplacementBuildsImmediately() throws Exception {
        ChunkManager manager = new ChunkManager(null, null);
        try {
            var budget = (TerrainStreamingBudget) field(manager, "streaming");
            budget.beginFrame(0);
            Object owner = markColumnDirty(manager, 4, -6, 1 << ChunkManager.CAT_SOLID);

            assertFalse(booleanField(owner, "urgentBuild"));
            assertEquals(1L, longField(owner, "dirtySinceTick"));
            assertEquals(5L, longField(owner, "settleUntilTick"));

            budget.beginFrame(2 * TerrainStreamingBudget.PERIOD_NS);
            markColumnDirty(manager, 4, -6, 1 << ChunkManager.CAT_CUTOUT);
            assertEquals(1L, longField(owner, "dirtySinceTick"));
            assertEquals(7L, longField(owner, "settleUntilTick"),
                    "Each fresh streamed section extends the short coalescing window");

            invoke(manager, "markColumnDirty",
                    new Class<?>[]{int.class, int.class, int.class, boolean.class},
                    4, -6, 1 << ChunkManager.CAT_OVERLAY, true);
            assertFalse(booleanField(owner, "urgentBuild"),
                    "Repeated captures of an unpublished column must keep settling");
            assertEquals(7L, longField(owner, "settleUntilTick"));

            set(owner, "hasPublishedState", true);
            budget.beginFrame(3 * TerrainStreamingBudget.PERIOD_NS);
            invoke(manager, "markColumnDirty",
                    new Class<?>[]{int.class, int.class, int.class, boolean.class},
                    4, -6, 1 << ChunkManager.CAT_OVERLAY, true);
            assertTrue(booleanField(owner, "urgentBuild"));
            assertEquals(4L, longField(owner, "settleUntilTick"),
                    "A replacement must bypass stream settling");
        } finally {
            manager.destroy();
        }
    }

    private static Object newDetachedResult(long accountedBytes) throws Exception {
        Class<?> ownerType = nested("ColumnRenderState");
        Constructor<?> ownerConstructor = ownerType.getDeclaredConstructor(
                long.class, int.class, int.class);
        ownerConstructor.setAccessible(true);
        Object owner = ownerConstructor.newInstance(0L, 0, 0);
        return newResult(owner, 0, 0, new int[ChunkManager.CAT_COUNT],
                0, accountedBytes);
    }

    private static Object readyEmptyColumn(ChunkManager manager, int cx, int cz)
            throws Exception {
        terrain(manager).addSection(cx, 0, cz, 1, "live");
        Object owner = markColumnDirty(manager, cx, cz, 1 << ChunkManager.CAT_SOLID);
        set(owner, "dirtyMask", 0);
        set(owner, "buildInFlight", true);
        Object result = newResult(owner, intField(owner, "generation"),
                1 << ChunkManager.CAT_SOLID, new int[ChunkManager.CAT_COUNT],
                intField(manager, "epoch"), 0);
        set(result, "pages", new BlockMeshBuilder.MeshPage[0]);
        set(result, "complete", true);
        queue(manager, "readyQueue").add(result);
        atomicInteger(manager, "pendingResults").incrementAndGet();
        return owner;
    }

    private static Object newResult(Object owner, int generation, int categoryMask,
                                    int[] fingerprints, int epoch,
                                    long accountedBytes) throws Exception {
        Class<?> resultType = nested("MeshBuildResult");
        Constructor<?> constructor = resultType.getDeclaredConstructor(
                nested("ColumnRenderState"), int.class, int.class,
                int[].class, int.class, long.class, java.util.Set.class);
        constructor.setAccessible(true);
        return constructor.newInstance(owner, generation, categoryMask,
                fingerprints, epoch, accountedBytes, java.util.Set.of(
                        new org.edtp.kavora.terrain.lod.NearSection(
                                intField(owner, "cx"), 0, intField(owner, "cz"))));
    }

    private static Object newCursor(Object result) throws Exception {
        Class<?> cursorType = nested("MeshInstallCursor");
        Constructor<?> constructor = cursorType.getDeclaredConstructor(nested("MeshBuildResult"));
        constructor.setAccessible(true);
        return constructor.newInstance(result);
    }

    private static Object markColumnDirty(ChunkManager manager, int cx, int cz,
                                          int categoryMask) throws Exception {
        return invoke(manager, "markColumnDirty",
                new Class<?>[]{int.class, int.class, int.class, boolean.class},
                cx, cz, categoryMask, false);
    }

    private static Object newInstalledPage(KavoraInstance instance, int category,
                                           int categoryFlags) throws Exception {
        Class<?> pageType = nested("InstalledMeshPage");
        Constructor<?> constructor = pageType.getDeclaredConstructor(
                KavoraInstance.class, int.class, int.class);
        constructor.setAccessible(true);
        return constructor.newInstance(instance, category, categoryFlags);
    }

    private static void addPage(Object cursor, TrackingInstance instance, int category,
                                int categoryFlags) throws Exception {
        pages(cursor, "installedPages").add(
                newInstalledPage(instance, category, categoryFlags));
    }

    private static boolean rollbackOne(ChunkManager manager, Object cursor) throws Exception {
        return (boolean) invoke(manager, "rollbackNextActiveInstallPage",
                new Class<?>[]{nested("MeshInstallCursor"), RemixAPI.class}, cursor, null);
    }

    private static boolean isStale(ChunkManager manager, Object result) throws Exception {
        return (boolean) invoke(manager, "isStale",
                new Class<?>[]{nested("MeshBuildResult")}, result);
    }

    private static Object invoke(Object target, String name, Class<?>[] parameterTypes,
                                 Object... arguments) throws Exception {
        Method method = target.getClass().getDeclaredMethod(name, parameterTypes);
        method.setAccessible(true);
        return method.invoke(target, arguments);
    }

    private static Class<?> nested(String simpleName) {
        return Arrays.stream(ChunkManager.class.getDeclaredClasses())
                .filter(type -> type.getSimpleName().equals(simpleName))
                .findFirst()
                .orElseThrow();
    }

    private static TerrainState terrain(ChunkManager manager) throws Exception {
        return (TerrainState) field(manager, "terrain");
    }

    private static TerrainAssetRetirementQueue retirementQueue(ChunkManager manager)
            throws Exception {
        return (TerrainAssetRetirementQueue) field(manager, "retirementQueue");
    }

    private static AtomicLong atomicLong(Object target, String name) throws Exception {
        return (AtomicLong) field(target, name);
    }

    private static AtomicInteger atomicInteger(Object target, String name) throws Exception {
        return (AtomicInteger) field(target, name);
    }

    @SuppressWarnings("unchecked")
    private static <T> ConcurrentLinkedQueue<T> queue(Object target, String name)
            throws Exception {
        return (ConcurrentLinkedQueue<T>) field(target, name);
    }

    @SuppressWarnings("unchecked")
    private static List<Object> pages(Object target, String name) throws Exception {
        return (List<Object>) field(target, name);
    }

    private static KavoraInstance pageInstance(Object page) throws Exception {
        return (KavoraInstance) field(page, "instance");
    }

    private static Object field(Object target, String name) throws Exception {
        Field field = target.getClass().getDeclaredField(name);
        field.setAccessible(true);
        return field.get(target);
    }

    private static void set(Object target, String name, Object value) throws Exception {
        Field field = target.getClass().getDeclaredField(name);
        field.setAccessible(true);
        field.set(target, value);
    }

    private static int intField(Object target, String name) throws Exception {
        Field field = target.getClass().getDeclaredField(name);
        field.setAccessible(true);
        return field.getInt(target);
    }

    private static long longField(Object target, String name) throws Exception {
        Field field = target.getClass().getDeclaredField(name);
        field.setAccessible(true);
        return field.getLong(target);
    }

    private static boolean booleanField(Object target, String name) throws Exception {
        Field field = target.getClass().getDeclaredField(name);
        field.setAccessible(true);
        return field.getBoolean(target);
    }

    private static final class TrackingMesh extends KavoraMesh {
        int disposeCalls;

        TrackingMesh() {
            super(new KavoraMeshSurface[0]);
        }

        @Override
        public void disposeData() {
            disposeCalls++;
            super.disposeData();
        }
    }

    private static final class TrackingInstance extends KavoraInstance {
        int categoryFlags;
        int drawCalls;
        final boolean failDraw;

        TrackingInstance(boolean failDraw) {
            super(new KavoraMesh(new KavoraMeshSurface[0]));
            this.failDraw = failDraw;
        }

        @Override
        public TrackingInstance setCategoryFlags(int flags) {
            categoryFlags = flags;
            return this;
        }

        @Override
        public void drawFast(RemixAPI api) {
            drawCalls++;
            if (failDraw) throw new IllegalStateException("synthetic hide failure");
        }
    }

}
