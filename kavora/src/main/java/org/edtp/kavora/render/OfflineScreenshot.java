/*
 * SPDX-FileCopyrightText: 2026 Kavora contributors
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.render;

import com.mojang.blaze3d.pipeline.TextureTarget;
import com.mojang.renderpearl.api.GpuFormat;
import net.minecraft.client.Minecraft;
import net.minecraft.client.Screenshot;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.network.chat.Component;
import org.edtp.kavora.sdk.RemixAPI;
import org.edtp.kavora.sdk.SubmitInfo;
import org.edtp.kavora.settings.KavoraQualityPresets;
import org.edtp.kavora.settings.KavoraSettings;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/** Takes a world-only, full-resolution PNG from the runtime's linear HDR accumulation. */
public final class OfflineScreenshot {
    private enum Phase { QUEUED, RENDERING, SAVING, FINISHED }

    private static final Logger LOGGER = LoggerFactory.getLogger(OfflineScreenshot.class);
    private static final String PROGRESS_KEY = "rtx.accumulation.offlineScreenshotProgress";
    private static final int ACCUMULATION_ONLY = -1;
    private static final int SURFACE_NRC_FAILED = -2;
    private static final int ALLOCATION_FAILED = -3;

    private final Minecraft client;
    private final ClientLevel level;
    private final int samples;
    private final String nativeSettings;
    private final boolean proceduralClouds;
    private final SubmitInfo replay = new SubmitInfo();
    private boolean snapshotSubmitted;
    private Phase phase = Phase.QUEUED;
    private int completed;

    public OfflineScreenshot(Minecraft client, int targetHeight, int samples, int dlssProfile, boolean rayReconstruction,
                             KavoraSettings quality) {
        this.client = client;
        this.level = client.level;
        this.samples = samples;
        this.nativeSettings = samples + "\nrtx.enableRayReconstruction = " + rayReconstruction
                + "\nrtx.qualityDLSS = " + dlssProfile + "\n"
                + KavoraQualityPresets.offlineNativeOptions(quality);
        this.proceduralClouds = (Boolean) quality.byId("clouds.procedural").get();
        var color = client.gameRenderer.mainRenderTarget().getColorTexture();
        replay.sceneHeight = targetHeight == 0 ? color.getHeight(0) : targetHeight;
        replay.sceneWidth = Math.max(1, (int) Math.round((double) color.getWidth(0) * replay.sceneHeight / color.getHeight(0)));
    }

    public boolean inWorld() { return client.level == level; }
    public boolean isRendering() { return phase == Phase.RENDERING; }
    public boolean isFinished() { return phase == Phase.FINISHED; }
    public boolean canCancel() { return phase == Phase.QUEUED || phase == Phase.RENDERING; }
    public String nativeSettings() { return nativeSettings; }
    public boolean proceduralClouds() { return proceduralClouds; }
    public boolean hasSnapshot() { return snapshotSubmitted; }
    public SubmitInfo replay() { return replay; }

    /** Present the HUD once before entering the reference renderer for the first sample. */
    public void onPresented() {
        if (phase == Phase.QUEUED) phase = Phase.RENDERING;
    }

    public void setExtent(SubmitInfo scene) {
        scene.sceneWidth = replay.sceneWidth;
        scene.sceneHeight = replay.sceneHeight;
    }

    public void sceneSubmitted() {
        snapshotSubmitted = true;
    }

    public void onComposited(RemixAPI api, KavoraInterop images) {
        try {
            int progress = Integer.parseInt(api.getConfigVariableResolved(PROGRESS_KEY));
            boolean accumulationOnly = progress == ACCUMULATION_ONLY;
            if (progress < 0 && !accumulationOnly) {
                throw new IllegalStateException(switch (progress) {
                    case SURFACE_NRC_FAILED -> "Offline screenshot Surface NRC query and training failed";
                    case ALLOCATION_FAILED -> "Offline screenshot render resource allocation failed";
                    default -> "Offline screenshot failed (runtime status " + progress + ")";
                });
            }
            completed = accumulationOnly ? samples : progress;
            if (completed < samples || !images.isSceneReady()) return;
            if (!images.hasOutputExtent(replay.sceneWidth, replay.sceneHeight)) {
                throw new IllegalStateException("Unexpected offline screenshot extent");
            }
            save(images, accumulationOnly);
        } catch (RuntimeException failure) {
            fail(failure);
        }
    }

    private void save(KavoraInterop images, boolean accumulationOnly) {
        var target = new TextureTarget("Kavora offline screenshot", replay.sceneWidth, replay.sceneHeight,
                GpuFormat.RGBA16_FLOAT, null);
        try {
            if (!images.blitColor(target.getColorTexture())) {
                throw new IllegalStateException("Offline screenshot color image is unavailable");
            }
            Screenshot.grab(client.gameDirectory, target, message -> client.execute(() -> {
                target.destroyBuffers();
                phase = Phase.FINISHED;
                if (accumulationOnly) client.showDebugChat(text("accumulation_only"));
                client.showDebugChat(message);
            }));
        } catch (RuntimeException failure) {
            target.destroyBuffers();
            throw failure;
        }
        phase = Phase.SAVING;
    }

    public void fail(Exception failure) {
        LOGGER.error("Could not render offline screenshot", failure);
        phase = Phase.FINISHED;
        client.showDebugChat(text("failed"));
    }

    public void extractProgress(GuiGraphicsExtractor gui) {
        Component label = phase == Phase.SAVING ? text("saving")
                : Component.translatable("kavora.screenshot.progress", completed, samples);
        int centerX = gui.guiWidth() / 2;
        int barY = gui.guiHeight() - 67;
        int barWidth = Math.max(1, Math.min(180, gui.guiWidth() - 24));
        int barX = centerX - barWidth / 2;
        int filled = barWidth * Math.min(completed, samples) / samples;
        gui.fill(barX - 6, barY - 16, barX + barWidth + 6, barY + 10, 0xd0101010);
        gui.centeredText(client.font, label, centerX, barY - 12, 0xffffffff);
        gui.fill(barX, barY, barX + barWidth, barY + 4, 0xff343434);
        if (filled > 0) gui.fill(barX, barY, barX + filled, barY + 4, 0xff80c25a);
    }

    private static Component text(String key) {
        return Component.translatable("kavora.screenshot." + key);
    }
}
