/*
 * SPDX-FileCopyrightText: 2026 Kavora contributors
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.mixin;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.Gui;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.Hud;
import net.minecraft.client.gui.components.toasts.ToastManager;
import net.minecraft.client.renderer.state.gui.GuiRenderState;
import org.edtp.kavora.KavoraMod;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.ModifyVariable;

/** Draws the capture progress independently of the gameplay HUD and its visibility setting. */
@Mixin(Gui.class)
abstract class GuiScreenshotMixin {
    @ModifyVariable(method = "extractRenderState", at = @At("HEAD"), argsOnly = true, ordinal = 0)
    private boolean kavora$hideGameplayHudForScreenshot(boolean drawHud) {
        return drawHud && !kavora$isScreenshotPreview();
    }

    @WrapOperation(method = "extractRenderState", at = @At(value = "NEW",
            target = "(Lnet/minecraft/client/Minecraft;Lnet/minecraft/client/renderer/state/gui/GuiRenderState;II)Lnet/minecraft/client/gui/GuiGraphicsExtractor;"))
    private GuiGraphicsExtractor kavora$drawScreenshotProgress(Minecraft client, GuiRenderState state, int x, int y,
                                                                Operation<GuiGraphicsExtractor> original) {
        var graphics = original.call(client, state, x, y);
        var renderer = KavoraMod.renderer;
        if (renderer != null) renderer.extractOfflineScreenshotProgress(graphics);
        return graphics;
    }

    @WrapOperation(method = "extractRenderState", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/gui/components/toasts/ToastManager;extractRenderState(Lnet/minecraft/client/gui/GuiGraphicsExtractor;)V"))
    private void kavora$hideToastsForScreenshot(ToastManager toasts, GuiGraphicsExtractor graphics,
                                               Operation<Void> original) {
        if (!kavora$isScreenshotPreview()) original.call(toasts, graphics);
    }

    @WrapOperation(method = "extractRenderState", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/gui/Hud;extractDebugOverlay(Lnet/minecraft/client/gui/GuiGraphicsExtractor;)V"))
    private void kavora$hideDebugHudForScreenshot(Hud hud, GuiGraphicsExtractor graphics, Operation<Void> original) {
        if (!kavora$isScreenshotPreview()) original.call(hud, graphics);
    }

    @Unique
    private static boolean kavora$isScreenshotPreview() {
        var renderer = KavoraMod.renderer;
        return renderer != null && renderer.isShowingOfflineScreenshot();
    }
}
