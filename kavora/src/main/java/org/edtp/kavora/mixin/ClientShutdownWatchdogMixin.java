/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 */
package org.edtp.kavora.mixin;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.platform.ClientShutdownWatchdog;
import org.edtp.kavora.NativeRuntime;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

import java.time.Duration;

@Mixin(ClientShutdownWatchdog.class)
public abstract class ClientShutdownWatchdogMixin {
    @WrapOperation(method = "lambda$startShutdownWatchdog$0",
            at = @At(value = "INVOKE", target = "Ljava/lang/Thread;sleep(Ljava/time/Duration;)V"))
    private static void kavora$allowSharedDeviceDestruction(Duration timeout, Operation<Void> sleep) throws InterruptedException {
        long startedAt = System.nanoTime();
        sleep.call(timeout);
        // The driver can finish background shader compilation during vkDestroyDevice.
        if (NativeRuntime.waitForSharedDeviceDestruction(startedAt)) {
            sleep.call(timeout);
        }
    }
}
