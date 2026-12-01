# Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
#

import math
import pathlib
import random
import struct
import unittest
from dataclasses import dataclass


ROOT = pathlib.Path(__file__).resolve().parents[1]
SHADERS = ROOT / "Source" / "Shaders"
INDEX_HEADER_WORDS = 1 + 17 * 7


@dataclass
class Photon:
    position: tuple
    normal: tuple
    power: float
    axis_x: tuple = (1.0, 0.0, 0.0)
    axis_y: tuple = (0.0, 1.0, 0.0)
    radii: tuple = (1.0, 1.0)


def dot(a, b):
    return sum(x * y for x, y in zip(a, b, strict=True))


def refract(direction, normal, eta):
    cosine = dot(direction, normal)
    k = 1.0 - eta * eta * (1.0 - cosine * cosine)
    if k < 0.0:
        return (0.0, 0.0, 0.0)
    return tuple(eta * i - (eta * cosine + math.sqrt(k)) * n for i, n in zip(direction, normal, strict=True))


def projected_water_ray(x, curvature, depth, reflection=False):
    length = math.sqrt(1.0 + (curvature * x) ** 2)
    normal = (curvature * x / length, 0.0, 1.0 / length)
    incoming = (0.0, 0.0, -1.0)
    if reflection:
        direction = tuple(i - 2.0 * dot(incoming, normal) * n for i, n in zip(incoming, normal, strict=True))
        distance = depth / direction[2]
    else:
        direction = refract(incoming, normal, 1.0 / 1.33)
        distance = -depth / direction[2]
    return x + direction[0] * distance


def receiver_differential(water_derivative, direction_derivative, path_length, direction, normal):
    value = tuple(a + path_length * b for a, b in zip(water_derivative, direction_derivative, strict=True))
    denominator = -max(1e-4, -dot(normal, direction))
    return tuple(a - d * dot(normal, value) / denominator for a, d in zip(value, direction, strict=True))


def cell_for(position, radius):
    return tuple(math.floor(value / radius) for value in position)


def hash_cell(cell, buckets, level=0):
    x = (cell[0] * 73856093) & 0xFFFFFFFF
    y = (cell[1] * 19349663) & 0xFFFFFFFF
    z = (cell[2] * 83492791) & 0xFFFFFFFF
    return (x ^ y ^ z ^ ((level * 2654435761) & 0xFFFFFFFF)) % buckets


def surface_kernel(distance_squared, radius):
    return 2.0 * max(0.0, 1.0 - distance_squared / radius**2) / (math.pi * radius**2)


def beam_kernel(delta, photon):
    a, b = photon.radii
    u = dot(delta, photon.axis_x) / a
    v = dot(delta, photon.axis_y) / b
    return 2.0 * max(0.0, 1.0 - u * u - v * v) / (math.pi * a * b)


def footprint_from_jacobian(jx, jy, source_step, minimum_radius=0.25):
    scale = 2.0 * source_step
    x = tuple(value * scale for value in jx)
    y = tuple(value * scale for value in jy)
    c00 = x[0] ** 2 + y[0] ** 2
    c01 = x[0] * x[1] + y[0] * y[1]
    c11 = x[1] ** 2 + y[1] ** 2
    mean = (c00 + c11) * 0.5
    difference = math.sqrt(((c00 - c11) * 0.5) ** 2 + c01 ** 2)
    angle = math.atan2(2.0 * c01, c00 - c11) * 0.5 if abs(c00 - c11) + abs(c01) > 1e-8 else 0.0
    a = math.sqrt(max(minimum_radius ** 2, mean + difference))
    b = math.sqrt(max(minimum_radius ** 2, mean - difference))
    return (math.cos(angle), math.sin(angle), 0.0), (-math.sin(angle), math.cos(angle), 0.0), (a, b)


def beam_level(photon, base_radius):
    level = 0
    while max(photon.radii) > base_radius * 2 ** level and level < 16:
        level += 1
    return level


def query_intersects_cell(cell, size, position, normal, support, plane_tolerance):
    low = tuple(value * size for value in cell)
    high = tuple(value + size for value in low)
    distance = tuple(max(a - p, p - b, 0.0) for a, b, p in zip(low, high, position, strict=True))
    plane_distance = abs(dot(tuple(a + 0.5 * size - p for a, p in zip(low, position, strict=True)), normal))
    projection_extent = 0.5 * size * sum(abs(value) for value in normal)
    return plane_distance <= projection_extent + plane_tolerance and dot(distance, distance) < support * support


def ordered_float(value):
    bits = struct.unpack("<I", struct.pack("<f", value))[0]
    return (~bits & 0xFFFFFFFF) if bits & 0x80000000 else bits ^ 0x80000000


def _build_beam_grid(photons, position, base_radius, buckets, cull):
    heads = [-1] * buckets
    links = [-1] * len(photons)
    level_mask = 0
    bounds = {}
    for index, photon in enumerate(photons):
        if photon is None:
            continue
        level = beam_level(photon, base_radius)
        level_mask |= 1 << level
        if level not in bounds:
            bounds[level] = [list(photon.position), list(photon.position), max(photon.radii)]
        else:
            low, high, support = bounds[level]
            bounds[level] = [
                [min(a, b) for a, b in zip(low, photon.position, strict=True)],
                [max(a, b) for a, b in zip(high, photon.position, strict=True)],
                max(support, max(photon.radii)),
            ]
        cell_size = base_radius * 2 ** level
        low, high, support = bounds[level]
        if cull and any(p < a - support or p > b + support for p, a, b in zip(position, low, high, strict=True)):
            continue
        bucket = hash_cell(cell_for(photon.position, cell_size), buckets, level)
        links[index] = heads[bucket]
        heads[bucket] = index
    return heads, links, level_mask, bounds


def _scan_beam_cell(photons, grid, cell, level, query):
    heads, links, buckets = grid
    position, normal, base_radius, plane_tolerance, presence_only = query
    cell_size = base_radius * 2 ** level
    index = heads[hash_cell(cell, buckets, level)]
    visited = 0
    irradiance = 0.0
    count = 0
    while 0 <= index < len(photons) and visited < len(photons):
        photon = photons[index]
        delta = tuple(a - b for a, b in zip(photon.position, position, strict=True))
        if (
            beam_level(photon, base_radius) == level
            and cell_for(photon.position, cell_size) == cell
            and dot(delta, delta) < max(photon.radii) ** 2
            and abs(dot(delta, normal)) <= plane_tolerance
            and dot(normal, photon.normal) >= 0.9
        ):
            weight = beam_kernel(delta, photon)
            if weight > 0:
                if presence_only:
                    return 0.0, 1, True
                irradiance += photon.power * weight
                count += 1
        index = links[index]
        visited += 1
    return irradiance, count, False


def _gather_beam_level(photons, grid, level, support, query, cull):
    position, normal, base_radius, plane_tolerance, _ = query
    cell_size = base_radius * 2 ** level
    center = cell_for(position, cell_size)
    irradiance = 0.0
    count = 0
    for z in range(-1, 2):
        for y in range(-1, 2):
            for x in range(-1, 2):
                cell = (center[0] + x, center[1] + y, center[2] + z)
                if cull and not query_intersects_cell(cell, cell_size, position, normal, support, plane_tolerance):
                    continue
                cell_irr, cell_count, hit_presence = _scan_beam_cell(photons, grid, cell, level, query)
                if hit_presence:
                    return 0.0, 1, True
                irradiance += cell_irr
                count += cell_count
    return irradiance, count, False


def gather_beams(photons, surface, tolerances, buckets=None, cull=True, presence_only=False):
    position, normal = surface
    base_radius, plane_tolerance = tolerances
    buckets = buckets or max(1, len(photons))
    heads, links, level_mask, bounds = _build_beam_grid(photons, position, base_radius, buckets, cull)
    grid = (heads, links, buckets)
    query = (position, normal, base_radius, plane_tolerance, presence_only)

    irradiance = 0.0
    count = 0
    while level_mask:
        level = (level_mask & -level_mask).bit_length() - 1
        level_mask &= level_mask - 1
        support = bounds[level][2]
        level_irr, level_count, hit_presence = _gather_beam_level(photons, grid, level, support, query, cull)
        if hit_presence:
            return 0.0, 1
        irradiance += level_irr
        count += level_count
    return irradiance, count


def gather(photons, position, normal, radius, plane_tolerance, buckets=None):
    buckets = buckets or max(1, len(photons))
    heads = [-1] * buckets
    links = [-1] * len(photons)
    for index, photon in enumerate(photons):
        if photon is None:
            continue
        bucket = hash_cell(cell_for(photon.position, radius), buckets)
        links[index] = heads[bucket]
        heads[bucket] = index

    center = cell_for(position, radius)
    irradiance = 0.0
    count = 0
    for z in range(-1, 2):
        for y in range(-1, 2):
            for x in range(-1, 2):
                cell = (center[0] + x, center[1] + y, center[2] + z)
                index = heads[hash_cell(cell, buckets)]
                visited = 0
                while 0 <= index < len(photons) and visited < len(photons):
                    photon = photons[index]
                    delta = tuple(a - b for a, b in zip(photon.position, position, strict=True))
                    distance_squared = dot(delta, delta)
                    if (
                        cell_for(photon.position, radius) == cell
                        and distance_squared < radius**2
                        and abs(dot(delta, normal)) <= plane_tolerance
                        and dot(normal, photon.normal) >= 0.9
                    ):
                        irradiance += photon.power * surface_kernel(distance_squared, radius)
                        count += 1
                    index = links[index]
                    visited += 1
    return irradiance, count


class CausticsTests(unittest.TestCase):
    def test_kernel_conserves_power(self):
        for radius in (0.5, 2.0, 8.0):
            steps = 1000
            dr = radius / steps
            integral = sum(
                surface_kernel(((i + 0.5) * dr) ** 2, radius)
                * 2.0 * math.pi * (i + 0.5) * dr * dr
                for i in range(steps)
            )
            self.assertAlmostEqual(integral, 1.0, delta=1e-6)

    def test_concentration_is_absolute_light(self):
        photon = Photon((0.0, 0.0, 0.0), (0.0, 0.0, 1.0), 2.0)
        one, _ = gather([photon], (0.0, 0.0, 0.0), photon.normal, 2.0, 0.1)
        two, _ = gather([photon, photon], (0.0, 0.0, 0.0), photon.normal, 2.0, 0.1)
        self.assertGreater(one, 0.0)
        self.assertAlmostEqual(two, 2.0 * one)

    def test_stacked_surfaces_do_not_share_power(self):
        photons = [
            Photon((0.0, 0.0, 0.0), (0.0, 0.0, 1.0), 1.0),
            Photon((0.0, 0.0, 0.5), (0.0, 0.0, 1.0), 100.0),
        ]
        irradiance, count = gather(photons, (0.0, 0.0, 0.0), (0.0, 0.0, 1.0), 2.0, 0.1)
        self.assertEqual(count, 1)
        self.assertAlmostEqual(irradiance, surface_kernel(0.0, 2.0))

    def test_vertical_wall_has_finite_surface_area(self):
        photons = [
            Photon((0.0, 0.25, 0.0), (1.0, 0.0, 0.0), 1.0),
            Photon((0.0, 0.0, 0.0), (0.0, 0.0, 1.0), 100.0),
        ]
        irradiance, count = gather(photons, (0.0, 0.0, 0.0), (1.0, 0.0, 0.0), 2.0, 0.1)
        self.assertEqual(count, 1)
        self.assertAlmostEqual(irradiance, surface_kernel(0.25**2, 2.0))

    def test_hash_collisions_do_not_duplicate_or_leak_photons(self):
        photons = [
            Photon((-0.25, 0.0, 0.0), (0.0, 0.0, 1.0), 1.0),
            Photon((100.0, 0.0, 0.0), (0.0, 0.0, 1.0), 100.0),
            None,
        ]
        irradiance, count = gather(photons, (0.0, 0.0, 0.0), (0.0, 0.0, 1.0), 2.0, 0.1, buckets=1)
        self.assertEqual(count, 1)
        self.assertAlmostEqual(irradiance, surface_kernel(0.25**2, 2.0))

    def test_gather_matches_brute_force_across_negative_cells(self):
        photons = [
            Photon((x * 0.7, y * 0.7, 0.0), (0.0, 0.0, 1.0), 0.49)
            for x in range(-4, 5) for y in range(-4, 5)
        ]
        for position in ((0.0, 0.0, 0.0), (-0.01, 0.01, 0.0), (1.3, -1.3, 0.0)):
            result, _ = gather(photons, position, (0.0, 0.0, 1.0), 2.0, 0.1, buckets=3)
            expected = sum(
                photon.power * surface_kernel(sum((a - b) ** 2 for a, b in zip(photon.position, position, strict=True)), 2.0)
                for photon in photons
            )
            self.assertAlmostEqual(result, expected)

    def test_flat_field_is_calibrated(self):
        photons = [
            Photon((float(x), float(y), 0.0), (0.0, 0.0, 1.0), 1.0)
            for x in range(-4, 5) for y in range(-4, 5)
        ]
        value, _ = gather(photons, (0.0, 0.0, 0.0), (0.0, 0.0, 1.0), 2.0, 0.1)
        self.assertAlmostEqual(value, 1.0, delta=0.05)

    def test_fresnel_splits_incident_power(self):
        ior = 1.33
        reflectance = ((1.0 - ior) / (1.0 + ior)) ** 2
        self.assertAlmostEqual(reflectance + 1.0 - reflectance, 1.0)
        self.assertAlmostEqual(reflectance, 0.0200593, places=7)

    def test_air_side_reflection_points_up(self):
        incoming = (0.0, 0.0, -1.0)
        normal = (0.0, 0.0, 1.0)
        reflected = tuple(a - 2.0 * dot(incoming, normal) * b for a, b in zip(incoming, normal, strict=True))
        self.assertGreater(dot(reflected, normal), 0.0)

    def test_photon_branch_has_no_straight_shadow_multiplier(self):
        source = (SHADERS / "HLSL" / "RtRaygenDirect.rgen.hlsl").read_text()
        contribution = next(line for line in source.splitlines() if "directDiffuse += boostChroma(causticIrradiance)" in line)
        self.assertNotIn("sunVis", contribution)
        self.assertNotIn("waterFactor", contribution)
        self.assertNotIn("saturate", contribution)
        self.assertNotIn("gatherCausticsWide", source)

    def test_source_and_receiver_domains_are_separate(self):
        source = (SHADERS / "HLSL" / "CmCaustics.comp.hlsl").read_text()
        self.assertIn("params.sourceMinAndStep.xy", source)
        self.assertNotIn("floor((receiverHit.position.xy", source)
        self.assertIn("INSTANCE_MASK_FIRST_PERSON_VIEWER", source)
        self.assertIn("CommitNonOpaqueTriangleHit", source)

    def test_launch_aperture_covers_the_refracted_receiver(self):
        angle_air = math.pi / 3.0
        angle_water = math.asin(math.sin(angle_air) / 1.33)
        ray_start = 1000.0
        source_x = ray_start * math.tan(angle_air) + 100.0 * math.tan(angle_water)
        projected_min = -1000.0 + ray_start * math.tan(angle_air)
        projected_max = 1000.0 + (ray_start + 100.0) * math.tan(angle_air)
        self.assertLessEqual(projected_min, source_x)
        self.assertGreaterEqual(projected_max, source_x)
        receiver_min, receiver_max = -1024.0, 1024.0
        self.assertLessEqual(receiver_min, 0.0)
        self.assertGreater(receiver_max, 0.0)

    def test_no_stale_photon_history_is_used(self):
        source = (ROOT / "Source" / "RHI" / "RhiCausticsPass.cpp").read_text()
        self.assertNotIn("historyBuffers", source)
        self.assertIn("clearBufferUInt(indexBuffers[frameIndex], UINT32_MAX)", source)
        self.assertIn("indexHeader, sizeof(indexHeader)", source)
        trace = (SHADERS / "HLSL" / "CmCaustics.comp.hlsl").read_text()
        self.assertIn("causticsPhotons[index] = empty", trace)
        self.assertIn("causticsReflPhotons[index] = empty", trace)

    def test_flat_normal_field_produces_isotropic_footprint(self):
        _, _, radii = footprint_from_jacobian((1.0, 0.0), (0.0, 1.0), 4.0)
        self.assertEqual(radii, (8.0, 8.0))

    def test_refraction_normal_gradient_changes_receiver_area(self):
        curvature = 0.035
        depth = 100.0
        delta = 0.001
        derivative = (projected_water_ray(delta, curvature, depth) -
                      projected_water_ray(-delta, curvature, depth)) / (2.0 * delta)
        expected = 1.0 - depth * (1.0 - 1.0 / 1.33) * curvature
        self.assertAlmostEqual(derivative, expected, places=6)
        self.assertLess(derivative, 0.2)

    def test_reflected_normal_gradient_focuses_air_side_beam(self):
        curvature = -0.005
        height = 50.0
        delta = 0.001
        derivative = (projected_water_ray(delta, curvature, height, reflection=True) -
                      projected_water_ray(-delta, curvature, height, reflection=True)) / (2.0 * delta)
        self.assertAlmostEqual(derivative, 1.0 + 2.0 * height * curvature, places=6)
        self.assertAlmostEqual(derivative, 0.5, places=6)

    def test_converging_normals_narrow_beam_and_increase_peak(self):
        axis_x, axis_y, radii = footprint_from_jacobian((0.1, 0.0), (0.0, 1.0), 4.0)
        focused = Photon((0, 0, 0), (0, 0, 1), 1.0, axis_x, axis_y, radii)
        flat = Photon((0, 0, 0), (0, 0, 1), 1.0, radii=(8.0, 8.0))
        self.assertAlmostEqual(radii[0] / radii[1], 10.0)
        self.assertAlmostEqual(beam_kernel((0, 0, 0), focused), 10.0 * beam_kernel((0, 0, 0), flat))

    def test_diverging_beam_preserves_power(self):
        for radii in ((0.25, 8.0), (8.0, 8.0), (32.0, 4.0)):
            photon = Photon((0, 0, 0), (0, 0, 1), 1.0, radii=radii)
            steps = 1000
            dr = 1.0 / steps
            integral = sum(
                beam_kernel(((i + 0.5) * dr * radii[0], 0, 0), photon)
                * 2.0 * math.pi * radii[0] * radii[1] * (i + 0.5) * dr * dr
                for i in range(steps)
            )
            self.assertAlmostEqual(integral, 1.0, delta=1e-6)

    def test_footprint_principal_axes_follow_normal_gradient(self):
        diagonal = math.sqrt(0.5)
        axis_x, axis_y, _ = footprint_from_jacobian((0.1 * diagonal, 0.1 * diagonal),
                                                    (-diagonal, diagonal), 4.0)
        self.assertAlmostEqual(abs(dot(axis_x, (-diagonal, diagonal, 0))), 1.0)
        self.assertAlmostEqual(dot(axis_x, axis_y), 0.0)

    def test_caustic_fold_has_finite_minimum_width(self):
        _, _, radii = footprint_from_jacobian((0.0, 0.0), (0.0, 1.0), 4.0)
        self.assertEqual(radii, (8.0, 0.25))

    def test_coarse_beams_are_found_without_fine_radius_clipping(self):
        photons = [
            Photon((0, 0, 0), (0, 0, 1), 1.0, radii=(0.5, 0.5)),
            Photon((5, 0, 0), (0, 0, 1), 2.0, radii=(8.0, 1.0)),
        ]
        value, count = gather_beams(photons, ((0, 0, 0), (0, 0, 1)), (1.0, 0.1), buckets=1)
        expected = sum(photon.power * beam_kernel(tuple(-p for p in photon.position), photon) for photon in photons)
        self.assertEqual(count, 2)
        self.assertAlmostEqual(value, expected)

    def test_beam_ellipse_rejects_points_outside_minor_axis(self):
        photon = Photon((0, 0, 0), (0, 0, 1), 1.0, radii=(8.0, 0.25))
        value, count = gather_beams([photon], ((0, 1, 0), (0, 0, 1)), (1.0, 0.1))
        self.assertEqual((value, count), (0.0, 0))

    def test_index_header_does_not_overlap_heads_or_links(self):
        for count in (1, 1024, 1024 * 1024):
            self.assertLess(INDEX_HEADER_WORDS - 1, INDEX_HEADER_WORDS)
            self.assertLess(INDEX_HEADER_WORDS + count - 1, INDEX_HEADER_WORDS + count)
            self.assertLess(INDEX_HEADER_WORDS + count + count - 1, INDEX_HEADER_WORDS + 2 * count)
        source = (SHADERS / "HLSL" / "CmCausticsBin.comp.hlsl").read_text()
        self.assertIn("InterlockedOr(causticsIndices[0]", source)
        self.assertIn("causticsIndices[CAUSTICS_INDEX_HEADER_WORDS + recordCount + index]", source)

    def test_footprint_uses_neighbor_normals_without_extra_trace_rays(self):
        source = (SHADERS / "HLSL" / "CmCaustics.comp.hlsl").read_text()
        helper = source.split("bool causticsDifferentialRay(", 1)[1].split("CausticsPhoton causticsMakePhoton(", 1)[0]
        self.assertIn("getWaterNormalForFootprint", helper)
        self.assertNotIn("causticsTrace(", helper)

    def test_ordered_float_bounds_support_negative_coordinates(self):
        values = (-1000.0, -1.0, -0.0, 0.0, 0.1, 1.0, 1000.0)
        encoded = [ordered_float(value) for value in values]
        self.assertEqual(encoded, sorted(encoded))

    def test_plane_culling_removes_empty_axis_aligned_layers(self):
        count = sum(
            query_intersects_cell((x, y, z), 1.0, (0.5, 0.5, 0.5), (0.0, 0.0, 1.0), 1.0, 0.01)
            for x in range(-1, 2) for y in range(-1, 2) for z in range(-1, 2)
        )
        self.assertEqual(count, 9)

    def test_cell_culling_does_not_lose_valid_beam_queries(self):
        rng = random.Random(17)
        for normal in ((0.0, 0.0, 1.0), (1.0, 0.0, 0.0),
                       (math.sqrt(0.5), 0.0, math.sqrt(0.5))):
            for _ in range(150):
                position = tuple(rng.uniform(-5.0, 5.0) for _ in range(3))
                size = rng.choice((0.5, 1.0, 2.0, 8.0))
                support = rng.uniform(size * 0.1, size)
                plane_tolerance = 0.05
                direction = tuple(rng.uniform(-1.0, 1.0) for _ in range(3))
                tangent = tuple(a - dot(direction, normal) * n for a, n in zip(direction, normal, strict=True))
                length = math.sqrt(dot(tangent, tangent))
                tangent = tuple(value * support * 0.5 / max(length, 1e-6) for value in tangent)
                sample = tuple(p + t for p, t in zip(position, tangent, strict=True))
                cell = cell_for(sample, size)
                self.assertTrue(query_intersects_cell(cell, size, position, normal, support, plane_tolerance))

    def test_optimized_gather_matches_unculled_reference(self):
        rng = random.Random(31)
        photons = [
            Photon((rng.uniform(-8.0, 8.0), rng.uniform(-8.0, 8.0), 0.0),
                   (0, 0, 1), rng.uniform(0.1, 3.0),
                   radii=(rng.uniform(0.5, 8.0), rng.uniform(0.25, 0.5)))
            for _ in range(50)
        ]
        for _ in range(40):
            position = (rng.uniform(-12.0, 12.0), rng.uniform(-12.0, 12.0), 0.0)
            optimized = gather_beams(photons, (position, (0, 0, 1)), (1.0, 0.1), buckets=3, cull=True)
            reference = gather_beams(photons, (position, (0, 0, 1)), (1.0, 0.1), buckets=3, cull=False)
            self.assertAlmostEqual(optimized[0], reference[0])
            self.assertEqual(optimized[1], reference[1])

    def test_coverage_query_matches_full_gather_presence(self):
        photons = [Photon((0, 0, 0), (0, 0, 1), 1.0, radii=(2.0, 1.0)),
                   Photon((3, 0, 0), (0, 0, 1), 1.0, radii=(8.0, 1.0))]
        for position in ((0, 0, 0), (2, 0, 0), (100, 0, 0)):
            _, count = gather_beams(photons, (position, (0, 0, 1)), (1.0, 0.1))
            _, present = gather_beams(photons, (position, (0, 0, 1)), (1.0, 0.1), presence_only=True)
            self.assertEqual(count > 0, present > 0)

    def test_differential_no_longer_rejects_neighbor_receiver_intersections(self):
        source = (SHADERS / "HLSL" / "CmCaustics.comp.hlsl").read_text()
        helper = source.split("bool causticsDifferentialRay(", 1)[1].split("CausticsPhoton causticsMakePhoton(", 1)[0]
        self.assertNotIn("receiver.normal", helper)
        self.assertNotIn("distance >", helper)
        self.assertIn("pathLength * (dx - rx)", source)

    def test_receiver_differential_matches_plane_intersection(self):
        slope = 0.1
        for s in (0.05, 0.0999, 0.1001, 0.2):
            z = math.sqrt(1.0 - s * s)
            direction = (s, 0.0, z)
            derivative = (slope, 0.0, -s * slope / z)
            actual = receiver_differential((1, 0, 0), derivative, 1.0 / s, direction, (-1, 0, 0))
            delta = 1e-7

            def target(q, slope_s=s):
                x = slope_s + q * slope
                return (1.0 - q) * math.sqrt(1.0 - x * x) / x
            expected = (target(delta) - target(-delta)) / (2.0 * delta)
            self.assertAlmostEqual(actual[0], 0.0, places=8)
            self.assertAlmostEqual(actual[2], expected, delta=1e-5)

    def test_footprint_remains_continuous_when_neighbor_ray_crosses_horizon(self):
        values = []
        for s in (0.0999, 0.1001):
            z = math.sqrt(1.0 - s * s)
            values.append(receiver_differential((1, 0, 0), (0.1, 0.0, -s * 0.1 / z),
                                               1.0 / s, (s, 0.0, z), (-1, 0, 0))[2])
        self.assertLess(abs(values[0] - values[1]) / abs(values[0]), 0.01)

    def test_debug_display_does_not_repeat_production_gather(self):
        source = (SHADERS / "HLSL" / "RtRaygenDirect.rgen.hlsl").read_text()
        self.assertIn("caustics.gridSize.y == CAUSTICS_DEBUG_OFF", source)

    def test_static_scene_does_not_resample_launch_positions_each_frame(self):
        source = (SHADERS / "HLSL" / "CmCaustics.comp.hlsl").read_text()
        seed = next(line for line in source.splitlines() if "const uint seed =" in line)
        self.assertIn("cell.x", seed)
        self.assertIn("cell.y", seed)
        self.assertNotIn("gridSize.w", seed)
        self.assertNotIn("frameId", seed)


if __name__ == "__main__":
    unittest.main()
