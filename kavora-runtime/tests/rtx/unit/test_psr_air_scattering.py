# SPDX-FileCopyrightText: Copyright (c) 2026 Kavora contributors
# SPDX-License-Identifier: MIT
"""Check a full-ray fog control variate through clouds and discontinuous lighting."""
from pathlib import Path

import numpy as np


HERE = Path(__file__).resolve().parent
SHADERS = HERE.parents[2] / "src/dxvk/shaders"
EXTINCTION = np.array([[.19, .04, .012], [.021, .11, .048], [.065, .018, .12]])
SCATTERING = np.array([[.13, .035, .008], [.018, .06, .035], [.04, .013, .096]])
AMBIENT = np.array([.2, .4, .7])
BACKGROUND = np.array([.8, .46, 1.25])
GRADIENT = np.array([.013, .025, .009])
LIFT = np.array([.14, .08, .19])
PHASE = np.array([0., .7, 1.6])


def indirect(t, zone):
    return BACKGROUND + GRADIENT * t + LIFT * ((t >= zone[0]) & (t < zone[1]))


def lighting(t, zone):
    return indirect(t[:, None], zone) + .08 + .03 * np.cos(.11 * t[:, None] + PHASE)


def reference(zone, receiver, clouds):
    # Integrate each exponential exactly, independent of the shader's quadrature grid.
    mass, moment, lit_mass, direct = np.zeros((4, 3))
    transmission = np.ones(3)
    for i, (start, boundary) in enumerate(((0., 6.), (6., 16.), (16., 30.))):
        length = min(boundary, receiver) - start
        if length <= 0:
            break
        sigma = EXTINCTION[i]
        source = transmission * SCATTERING[i]
        integral = source * -np.expm1(-sigma * length) / sigma
        mass += integral
        moment += integral * (start + 1 / sigma - length / np.expm1(sigma * length))

        # Only the extra light switches at the zone boundaries. The field extends through all fog.
        a, b = np.clip(np.asarray(zone) - start, 0, length)
        lit_mass += source * np.exp(-sigma * a) * -np.expm1(-sigma * (b - a)) / sigma
        rate = -sigma + .11j
        wave = np.exp(1j * (.11 * start + PHASE)) * np.expm1(rate * length) / rate
        direct += .08 * integral + .03 * source * wave.real
        transmission *= np.exp(-length * sigma)
        if i < 2 and receiver > boundary:
            transmission *= clouds[i]
    centroid = np.divide(moment, mass, out=np.zeros(3), where=mass > 0)
    incident = direct + BACKGROUND * mass + GRADIENT * moment + LIFT * lit_mass
    return mass, centroid, transmission, AMBIENT * mass, incident


def check(dispatch):
    count = 65536
    cases = np.zeros((count, 2, 4), dtype=np.float32)
    cases[:, 0, 3] = (np.arange(count) + .5) / count
    for zone, end, clouds in [
        ((0, 30), 30, (1, 1)), ((3.25, 20.5), 30, (.31, .63)),
        ((6, 16), 24, (.19, .8)), ((7, 9.25), 15, (.63, .2)),
        ((4.25, 20), 5, (1, 1)), ((16, 25), 30, (0, 1)), ((33, 40), 30, (.45, .7)),
        ((1, 5), 6, (.15, .25)), ((6, 15), 16, (.42, 0)), ((20, 35), 40, (.5, .125)),
        ((0, 1), .0625, (1, 1)), ((0, .000125), 2.**-12, (1, 1)), ((0, 1), 0, (1, 1)),
    ]:
        cases[:, 0, :3] = [*zone, end]
        cases[:, 1, :2] = clouds
        output = dispatch(cases)
        mass, centroid, transmission, ambient, incident = reference(zone, end, clouds)
        for idx, expected in [(0, mass), (1, centroid), (4, ambient), (5, transmission)]:
            values = output[:, idx, :3]
            np.testing.assert_array_equal(values.max(axis=0), values.min(axis=0))
            np.testing.assert_allclose(values[0], expected, rtol=3e-5, atol=3e-7)
        t = output[:, 0, 3].astype(np.float64)
        if 0 < end <= .0625:
            # A single optically thin cell uses the original uniform proposal quantile.
            assert EXTINCTION[0].min() * end < .01
            np.testing.assert_allclose(t, cases[:, 0, 3] * end, rtol=3e-6, atol=1e-7)
        in_zone = (t >= zone[0]) & (t < zone[1])
        np.testing.assert_array_equal(in_zone, output[:, 1, 3] != 0)
        assert np.all((0 <= t) & (t <= min(end, 30)))
        if clouds[0] == 0:
            assert np.all(t <= 6)
        weight = output[:, 2, :3].astype(np.float64)
        correction = output[:, 3, :3].astype(np.float64)
        ordinary = weight * lighting(t, zone)
        corrected = ordinary + correction
        np.testing.assert_allclose(weight.mean(axis=0), mass, rtol=1e-3, atol=1e-6)
        np.testing.assert_allclose(corrected.mean(axis=0), incident, rtol=1e-3, atol=1e-6)
        radiance = output[:, 6, :3].astype(np.float64)
        np.testing.assert_allclose(radiance, ambient + corrected, rtol=3e-5, atol=2e-6)
        np.testing.assert_allclose(radiance.mean(axis=0), ambient + incident, rtol=1e-3, atol=1e-6)
        mean_error = np.abs(correction.mean(axis=0))
        assert np.all(mean_error <= 3 * correction.std(axis=0) / np.sqrt(count) + 1e-6)
        if zone == (0, 30) or zone == (3.25, 20.5):
            assert np.linalg.norm(corrected.std(axis=0)) < .4 * np.linalg.norm(ordinary.std(axis=0))

        # Every sampled depth subtracts the same packed control, including both sides of the light step.
        words = output[:, 4, 3].view(np.uint32)
        assert np.all(words == words[0])
        word = int(words[0])
        step = 2.**((word >> 27) - 24)
        proxy = np.array([word & 511, (word >> 9) & 511, (word >> 18) & 511]) * step
        expected = indirect(centroid, zone) if end > 0 else np.zeros(3)
        np.testing.assert_allclose(proxy, expected, rtol=0, atol=.5 * step + 2e-6)
        flat = correction + weight * proxy
        np.testing.assert_allclose(flat.max(axis=0) - flat.min(axis=0), 0, atol=3e-7)
        np.testing.assert_allclose(flat[0], mass * proxy, rtol=3e-5, atol=3e-7)


def main():
    import slangpy as spy

    device = spy.Device(type=spy.DeviceType.vulkan, compiler_options={
        "include_paths": [str(HERE), str(SHADERS)], "defines": {"__SLANG__": "1"}})
    program = device.load_program("psr_air_scattering.comp.slang", ["main"])
    kernel = device.create_compute_kernel(program)
    air = device.create_texture(type=spy.TextureType.texture_2d, format=spy.Format.rgba32_float, width=1, height=1,
                                usage=spy.TextureUsage.shader_resource)
    sampler = device.create_sampler()

    def dispatch(cases):
        source = device.create_buffer(data=cases, struct_size=32, usage=spy.BufferUsage.shader_resource)
        result = device.create_buffer(element_count=7 * len(cases), struct_size=16, usage=spy.BufferUsage.unordered_access)
        kernel.dispatch(thread_count=[len(cases), 1, 1],
                        vars={"Cases": source, "Results": result, "AirTable": air, "AirSampler": sampler})
        return result.to_numpy().view(np.float32).reshape(-1, 7, 4)

    check(dispatch)
    print("PASS full-ray RGB fog moments, cloud transmission, stepped lighting and signed proxy expectation")


if __name__ == "__main__":
    main()
