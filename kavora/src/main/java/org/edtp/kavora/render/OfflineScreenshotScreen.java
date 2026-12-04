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
import net.minecraft.client.gui.components.Button;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.network.chat.CommonComponents;
import net.minecraft.network.chat.Component;
import org.edtp.kavora.KavoraMod;
import org.edtp.kavora.sdk.RemixAPI;
import org.edtp.kavora.sdk.SubmitInfo;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/** Takes a world-only, full-resolution PNG from the runtime's linear HDR accumulation. */
public final class OfflineScreenshotScreen extends Screen {
    private static final Logger LOGGER = LoggerFactory.getLogger(OfflineScreenshotScreen.class);
    private static final String PROGRESS_KEY = "rtx.accumulation.offlineScreenshotProgress";

    private final Screen parent;
    private final ClientLevel level;
    private final int samples;
    private final SubmitInfo replay = new SubmitInfo();
    private boolean snapshotSubmitted;
    private boolean saving;
    private boolean failed;
    private int completed;
    private Button cancel;

    private OfflineScreenshotScreen(Minecraft client, Screen parent, int targetHeight, int samples) {
        super(text("title"));
        this.parent = parent;
        this.level = client.level;
        this.samples = samples;
        var color = client.gameRenderer.mainRenderTarget().getColorTexture();
        replay.sceneHeight = targetHeight == 0 ? color.getHeight(0) : targetHeight;
        replay.sceneWidth = Math.max(1, (int) Math.round((double) color.getWidth(0) * replay.sceneHeight / color.getHeight(0)));
    }

    public static boolean canTake(Minecraft client) {
        var renderer = KavoraMod.renderer;
        return client.level != null && KavoraMod.isRtxEnabled() && renderer != null && renderer.isSceneReady();
    }

    public static void open(Minecraft client, Screen parent, int targetHeight, int samples) {
        if (canTake(client)) client.gui.setScreen(new OfflineScreenshotScreen(client, parent, targetHeight, samples));
    }

    public static OfflineScreenshotScreen active(Minecraft client) {
        return client.gui.screen() instanceof OfflineScreenshotScreen screen && screen.level == client.level
                && !screen.saving && !screen.failed && KavoraMod.isRtxEnabled() ? screen : null;
    }

    public int samples() { return samples; }
    public boolean hasSnapshot() { return snapshotSubmitted; }
    public SubmitInfo replay() { return replay; }

    public void setExtent(SubmitInfo scene) {
        scene.sceneWidth = replay.sceneWidth;
        scene.sceneHeight = replay.sceneHeight;
    }

    public void sceneSubmitted() {
        snapshotSubmitted = true;
    }

    public void onComposited(RemixAPI api, KavoraInterop images) {
        try {
            completed = Integer.parseInt(api.getConfigVariableResolved(PROGRESS_KEY));
            if (completed < samples) return;
            if (images.renderWidth() != replay.sceneWidth || images.renderHeight() != replay.sceneHeight) {
                throw new IllegalStateException("Unexpected offline screenshot extent");
            }
            save(images);
        } catch (RuntimeException failure) {
            fail(failure);
        }
    }

    private void save(KavoraInterop images) {
        var client = minecraft;
        var target = new TextureTarget("Kavora offline screenshot", replay.sceneWidth, replay.sceneHeight,
                GpuFormat.RGBA16_FLOAT, null);
        try {
            if (!images.blitColor(target.getColorTexture())) {
                throw new IllegalStateException("Offline screenshot color image is unavailable");
            }
            Screenshot.grab(client.gameDirectory, target, message -> client.execute(() -> {
                target.destroyBuffers();
                if (client.gui.screen() == this) client.gui.setScreen(null);
                client.showDebugChat(message);
            }));
        } catch (RuntimeException failure) {
            target.destroyBuffers();
            throw failure;
        }
        saving = true;
        cancel.active = false;
    }

    public void fail(RuntimeException failure) {
        LOGGER.error("Could not render offline screenshot", failure);
        failed = true;
    }

    @Override
    protected void init() {
        cancel = addRenderableWidget(Button.builder(CommonComponents.GUI_CANCEL, button -> onClose())
                .bounds(width / 2 - 50, height / 2 + 32, 100, 20).build());
        cancel.active = !saving;
    }

    @Override
    public void tick() {
        if (failed || minecraft.level != level || !KavoraMod.isRtxEnabled()) {
            if (failed) minecraft.showDebugChat(text("failed"));
            if (minecraft.gui.screen() == this) minecraft.gui.setScreen(parent);
        }
    }

    @Override
    public void onClose() {
        if (!saving) minecraft.gui.setScreen(parent);
    }

    @Override
    public boolean isPauseScreen() {
        return false;
    }

    @Override
    public void extractRenderState(GuiGraphicsExtractor gui, int mouseX, int mouseY, float partialTick) {
        int centerX = width / 2;
        int centerY = height / 2;
        int barWidth = Math.max(1, Math.min(220, width - 24));
        int barX = centerX - barWidth / 2;
        int filled = barWidth * Math.min(completed, samples) / samples;
        gui.fill(barX - 8, centerY - 35, barX + barWidth + 8, centerY + 26, 0xd0101010);
        gui.centeredText(font, text(saving ? "saving" : "rendering"), centerX, centerY - 26, 0xffffffff);
        gui.fill(barX, centerY, barX + barWidth, centerY + 6, 0xff343434);
        gui.fill(barX, centerY, barX + filled, centerY + 6, 0xff80c25a);
        gui.centeredText(font, Component.translatable("kavora.screenshot.progress", completed, samples),
                centerX, centerY + 12, 0xffdddddd);
        super.extractRenderState(gui, mouseX, mouseY, partialTick);
    }

    private static Component text(String key) {
        return Component.translatable("kavora.screenshot." + key);
    }
}
