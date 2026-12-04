/*
 * SPDX-FileCopyrightText: 2026 Kavora contributors
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.screenshot;

import com.google.gson.GsonBuilder;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import net.caffeinemc.mods.sodium.api.config.ConfigEntryPoint;
import net.caffeinemc.mods.sodium.api.config.ConfigState;
import net.caffeinemc.mods.sodium.api.config.StorageEventHandler;
import net.caffeinemc.mods.sodium.api.config.option.Range;
import net.caffeinemc.mods.sodium.api.config.structure.ConfigBuilder;
import net.caffeinemc.mods.sodium.api.config.structure.OptionGroupBuilder;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.network.chat.Component;
import net.minecraft.resources.Identifier;
import org.edtp.kavora.KavoraMod;
import org.edtp.kavora.settings.KavoraQualityPresets;
import org.edtp.kavora.settings.KavoraSettings;
import org.edtp.kavora.settings.KavoraSettingsScreen;
import org.edtp.kavora.settings.KavoraSettingsStore;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;

public final class ScreenshotSettings implements ConfigEntryPoint {
    private static final Logger LOGGER = LoggerFactory.getLogger(ScreenshotSettings.class);
    private static final int DEFAULT_SAMPLES = 128;
    private static final Range SAMPLE_RANGE = new Range(16, 512, 16);
    private final Path config = FabricLoader.getInstance().getConfigDir().resolve("kavora-screenshot.json");
    private final KavoraSettingsStore qualityStore = new KavoraSettingsStore(
            FabricLoader.getInstance().getConfigDir().resolve("kavora-screenshot-quality.json"));
    private Resolution resolution = Resolution.CURRENT;
    private int samples = DEFAULT_SAMPLES;
    private KavoraSettings quality;

    @Override
    public void registerConfigLate(ConfigBuilder builder) {
        load();
        builder.registerOwnModOptions().setName("Kavora Screenshots")
                .setColorTheme(builder.createColorTheme().setBaseThemeRGB(0x76B900))
                .addPage(builder.createOptionPage().setName(text("title")).addOptionGroup(options(builder)));
    }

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

    private OptionGroupBuilder options(ConfigBuilder builder) {
        StorageEventHandler storage = this::save;
        return builder.createOptionGroup()
                .addOption(builder.createEnumOption(id("resolution"), Resolution.class)
                        .setName(text("resolution")).setTooltip(text("resolution.tip"))
                        .setDefaultValue(Resolution.CURRENT).setElementNameProvider(Resolution::label)
                        .setBinding(value -> resolution = value, () -> resolution)
                        .setStorageHandler(storage))
                .addOption(builder.createIntegerOption(id("samples"))
                        .setName(text("samples")).setTooltip(text("samples.tip"))
                        .setRange(SAMPLE_RANGE).setDefaultValue(DEFAULT_SAMPLES)
                        .setValueFormatter(value -> Component.literal(Integer.toString(value)))
                        .setBinding(value -> samples = value, () -> samples)
                        .setStorageHandler(storage))
                .addOption(builder.createExternalButtonOption(id("quality"))
                        .setName(text("quality")).setTooltip(text("quality.tip"))
                        .setScreenConsumer(parent -> {
                            var profile = quality();
                            Minecraft.getInstance().gui.setScreen(new KavoraSettingsScreen(
                                    parent, profile, () -> qualityStore.save(profile), text("quality")));
                        })
                        .setEnabledProvider(state -> KavoraMod.getRtxSettings() != null, ConfigState.UPDATE_ON_REBUILD))
                .addOption(builder.createExternalButtonOption(id("capture"))
                        .setName(text("capture")).setTooltip(text("capture.tip"))
                        .setScreenConsumer(parent -> {
                            if (KavoraMod.renderer != null) {
                                KavoraMod.renderer.takeOfflineScreenshot(resolution.height, samples, quality());
                            }
                        })
                        .setEnabledProvider(state -> KavoraMod.getRtxSettings() != null
                                && KavoraMod.renderer != null && KavoraMod.renderer.canTakeOfflineScreenshot(),
                                ConfigState.UPDATE_ON_REBUILD))
                .addOption(builder.createExternalButtonOption(id("cancel"))
                        .setName(text("cancel")).setTooltip(text("cancel.tip"))
                        .setScreenConsumer(parent -> {
                            if (KavoraMod.renderer != null) KavoraMod.renderer.cancelOfflineScreenshot();
                        })
                        .setEnabledProvider(state -> KavoraMod.renderer != null && KavoraMod.renderer.canCancelOfflineScreenshot(),
                                ConfigState.UPDATE_ON_REBUILD));
    }

    private static boolean validSamples(int samples) {
        return samples >= SAMPLE_RANGE.min() && samples <= SAMPLE_RANGE.max()
                && (samples - SAMPLE_RANGE.min()) % SAMPLE_RANGE.step() == 0;
    }

    private KavoraSettings quality() {
        if (quality == null) {
            quality = KavoraQualityPresets.createOfflineProfile(KavoraMod.getRtxSettings());
            qualityStore.load(quality);
        }
        return quality;
    }

    private void load() {
        if (!Files.isRegularFile(config)) return;
        try (var reader = Files.newBufferedReader(config)) {
            var values = JsonParser.parseReader(reader).getAsJsonObject();
            if (values.has("height")) resolution = Resolution.fromHeight(values.get("height").getAsInt());
            if (values.has("samples")) {
                int value = values.get("samples").getAsInt();
                if (validSamples(value)) samples = value;
            }
        } catch (IOException | RuntimeException e) {
            LOGGER.warn("Could not read screenshot settings from {}", config, e);
        }
    }

    private void save() {
        var values = new JsonObject();
        values.addProperty("height", resolution.height);
        values.addProperty("samples", samples);
        var temporary = config.resolveSibling(config.getFileName() + ".tmp");
        try {
            Files.createDirectories(config.getParent());
            Files.writeString(temporary, new GsonBuilder().setPrettyPrinting().create().toJson(values));
            Files.move(temporary, config, StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) {
            LOGGER.warn("Could not save screenshot settings to {}", config, e);
        }
    }

    private static Identifier id(String key) {
        return Identifier.fromNamespaceAndPath("kavora-screenshot", key);
    }

    static Component text(String key) {
        return Component.translatable("kavora.screenshot." + key);
    }
}
