/*
 * SPDX-FileCopyrightText: 2026 Kavora contributors
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.settings;

import net.caffeinemc.mods.sodium.api.config.ConfigState;
import net.caffeinemc.mods.sodium.api.config.option.Range;
import net.caffeinemc.mods.sodium.api.config.structure.ConfigBuilder;
import net.caffeinemc.mods.sodium.api.config.structure.OptionGroupBuilder;
import net.minecraft.network.chat.Component;
import net.minecraft.resources.Identifier;
import org.edtp.kavora.KavoraMod;

final class ScreenshotSettings {
    static final String RESOLUTION = "screenshotResolution";
    static final String SAMPLES = "screenshotSamples";
    private static final int DEFAULT_SAMPLES = 128;
    private static final Range SAMPLE_RANGE = new Range(16, 512, 16);

    enum Resolution {
        CURRENT(0), FHD(1080), QHD(1440), UHD(2160);

        final int height;

        Resolution(int height) {
            this.height = height;
        }

        static Resolution fromHeight(int height) {
            for (Resolution value : values()) if (value.height == height) return value;
            return CURRENT;
        }

        Component label() {
            return height == 0 ? text("resolution.current") : Component.literal(height + "p");
        }
    }

    static OptionGroupBuilder options(ConfigBuilder builder) {
        return builder.createOptionGroup()
                .addOption(builder.createEnumOption(id("resolution"), Resolution.class)
                        .setName(text("resolution")).setTooltip(text("resolution.tip"))
                        .setDefaultValue(Resolution.CURRENT).setElementNameProvider(Resolution::label)
                        .setBinding(value -> KavoraVideoSettings.stage(RESOLUTION, Integer.toString(value.height)),
                                ScreenshotSettings::resolution)
                        .setStorageHandler(KavoraVideoSettings::save))
                .addOption(builder.createIntegerOption(id("samples"))
                        .setName(text("samples")).setTooltip(text("samples.tip"))
                        .setRange(SAMPLE_RANGE).setDefaultValue(DEFAULT_SAMPLES)
                        .setValueFormatter(value -> Component.literal(Integer.toString(value)))
                        .setBinding(value -> KavoraVideoSettings.stage(SAMPLES, Integer.toString(value)),
                                ScreenshotSettings::samples)
                        .setStorageHandler(KavoraVideoSettings::save))
                .addOption(builder.createExternalButtonOption(id("capture"))
                        .setName(text("capture")).setTooltip(text("capture.tip"))
                        .setScreenConsumer(parent -> {
                            if (KavoraMod.renderer != null) {
                                KavoraMod.renderer.takeOfflineScreenshot(resolution().height, samples());
                            }
                        })
                        .setEnabledProvider(state -> KavoraMod.renderer != null && KavoraMod.renderer.canTakeOfflineScreenshot(),
                                ConfigState.UPDATE_ON_REBUILD))
                .addOption(builder.createExternalButtonOption(id("cancel"))
                        .setName(text("cancel")).setTooltip(text("cancel.tip"))
                        .setScreenConsumer(parent -> {
                            if (KavoraMod.renderer != null) KavoraMod.renderer.cancelOfflineScreenshot();
                        })
                        .setEnabledProvider(state -> KavoraMod.renderer != null && KavoraMod.renderer.canCancelOfflineScreenshot(),
                                ConfigState.UPDATE_ON_REBUILD));
    }

    static boolean validResolution(int height) {
        return Resolution.fromHeight(height).height == height;
    }

    static boolean validSamples(int samples) {
        return samples >= SAMPLE_RANGE.min() && samples <= SAMPLE_RANGE.max()
                && (samples - SAMPLE_RANGE.min()) % SAMPLE_RANGE.step() == 0;
    }

    private static Resolution resolution() {
        return Resolution.fromHeight(KavoraVideoSettings.savedInt(RESOLUTION, 0));
    }

    private static int samples() {
        return KavoraVideoSettings.savedInt(SAMPLES, DEFAULT_SAMPLES);
    }

    private static Identifier id(String key) {
        return Identifier.fromNamespaceAndPath("kavora", "screenshot." + key);
    }

    static Component text(String key) {
        return Component.translatable("kavora.screenshot." + key);
    }
}
