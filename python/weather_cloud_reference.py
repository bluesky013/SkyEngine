"""Offline cloud transport validation; requires NumPy, never loads the engine.

The isotropic reference solves discrete-ordinate transport. The anisotropic study
checks our energy-normalized two-stream residual closure. Neither its angular shape
nor a local slab assumption is an exact heterogeneous-cloud solution or UE replica.
"""
import argparse
from functools import lru_cache
import json
import math
import sys
from pathlib import Path

import numpy as np
from numpy.polynomial.legendre import leggauss


@lru_cache(maxsize=8)
def quadrature(count):
    return leggauss(count)


def attenuation_mean(optical):
    return np.divide(-np.expm1(-optical), optical, out=np.ones_like(optical), where=optical != 0)


def slab_operators(optical, cells, angles):
    node, weight = quadrature(angles)
    mu, weight = (node + 1) / 2, weight / 2
    step = optical / cells
    ray_step = step / mu
    transmission = np.exp(-ray_step)
    mean = attenuation_mean(ray_step)
    distance = np.arange(cells)
    kernel = np.zeros(cells)
    kernel[0] = np.sum(weight * (1 - mean))
    if cells > 1:
        kernel[1:] = .5 * np.sum(weight * mean * (1 - transmission) *
                                 np.exp(-distance[:-1, None] * ray_step), axis=1)
    transport = kernel[np.abs(distance[:, None] - distance[None, :])]
    boundary = .5 * np.sum(weight * mean * np.exp(-distance[:, None] * ray_step), axis=1)
    flux = 2 * math.pi * np.sum(weight * mu * (1 - transmission) *
                               np.exp(-distance[:, None] * ray_step), axis=1)
    boundary_flux = 2 * math.pi * np.sum(weight * mu * np.exp(-optical / mu))
    return transport, boundary, flux, boundary_flux


def beam_field(optical, cells, lights, extinction_scale=1.0):
    step = optical / cells
    depth = optical - (np.arange(cells) + 1) * step
    mean = np.zeros(cells)
    ground = 0.0
    incoming = 0.0
    for illuminance, cosine in lights:
        if illuminance <= 0 or cosine <= 0:
            continue
        mean += (illuminance / (4 * math.pi) * np.exp(-extinction_scale * depth / cosine) *
                 attenuation_mean(np.full(cells, extinction_scale * step / cosine)))
        ground += illuminance * cosine * math.exp(-optical / cosine)
        incoming += illuminance * cosine
    return mean, ground, incoming


def summarize(optical, albedo, ground_albedo, lights, source, operators):
    transport, boundary, flux, boundary_flux = operators
    beam, direct_ground, incoming = beam_field(optical, len(source), lights)
    downward = direct_ground + np.dot(flux, source)
    ground_radiance = ground_albedo * downward / math.pi
    upward = np.dot(flux[::-1], source) + ground_radiance * boundary_flux
    mean = beam + transport @ source + boundary * ground_radiance
    absorption = 4 * math.pi * optical * (1 - albedo) * np.mean(mean)
    unresolved = albedo * mean - source
    return {
        'upward_flux': float(upward),
        'bottom_incident_flux': float(downward),
        'volume_absorption': float(absorption),
        'accounted_energy': float(upward + (1 - ground_albedo) * downward + absorption),
        'input_energy': incoming,
        'energy_residual': float(upward + (1 - ground_albedo) * downward + absorption - incoming),
        'unresolved_scattering': float(4 * math.pi * optical * np.mean(unresolved)),
        'negative_source_excess': float(4 * math.pi * optical * np.mean(np.maximum(-unresolved, 0))),
    }


def evaluate(optical, albedo=1.0, ground_albedo=0.0, lights=((1.0, 1.0),), cells=128, angles=32):
    operators = slab_operators(optical, cells, angles)
    transport, boundary, flux, _ = operators
    beam, direct_ground, _ = beam_field(optical, cells, lights)
    external = albedo * (beam + boundary * ground_albedo * direct_ground / math.pi)
    feedback = albedo * (transport + np.outer(boundary, flux) * ground_albedo / math.pi)
    reference = np.linalg.solve(np.eye(cells) - feedback, external)
    result = {'optical': optical, 'albedo': albedo, 'ground_albedo': ground_albedo,
              'reference': summarize(optical, albedo, ground_albedo, lights, reference, operators)}
    finite = external.copy()
    term = external.copy()
    for order in range(1, 4):
        if order > 1:
            term = feedback @ term
            finite += term
        result[f'finite_{order}'] = summarize(optical, albedo, ground_albedo, lights, finite, operators)
    if ground_albedo == 0:
        depth = optical * (np.arange(cells) + .5) / cells
        two_direction_escape = 1 - .5 * (np.exp(-depth) + np.exp(-(optical - depth)))
        for name, gate in [('octave_ue_shape', None), ('octave_two_direction', two_direction_escape),
                           ('octave_angular', np.sum(transport, axis=1))]:
            source = external.copy()
            for octave in (1, 2):
                factor = .5 ** (2 ** octave - 1)
                transmitted, _, _ = beam_field(optical, cells, lights, factor)
                retention = 1.0 if gate is None else (albedo * gate) ** octave
                source += albedo * factor * retention * transmitted
            result[name] = summarize(optical, albedo, ground_albedo, lights, source, operators)
            single = result['finite_1']
            result[name]['higher_escape_flux'] = (
                result[name]['upward_flux'] + result[name]['bottom_incident_flux'] -
                single['upward_flux'] - single['bottom_incident_flux'])
    return result


def exponential_integral(rate, length):
    return length * attenuation_mean(np.asarray(rate * length))


def exponential_product(a, b, length):
    difference = abs(a - b)
    return np.exp(-min(a, b) * length) * exponential_integral(difference, length)


def hg_directions(g, cosine, count):
    node, weight = quadrature(count)
    positive, weight = (node + 1) / 2, weight / 2
    vertical = np.concatenate((-positive, positive))
    weight = np.concatenate((weight, weight))
    phi = (np.arange(count) + .5) * (2 * math.pi / count)
    angle = (cosine * vertical[:, None] + math.sqrt(max(0, 1 - cosine * cosine)) *
             np.sqrt(np.maximum(0, 1 - vertical * vertical))[:, None] * np.cos(phi))
    probability = weight[:, None] * (1 - g * g) / (2 * count * (1 + g * g - 2 * g * angle) ** 1.5)
    return np.repeat(vertical, count), (probability / np.sum(probability)).ravel()


def hg_importance_directions(g, cosine, count, azimuths):
    node, weight = quadrature(count)
    unit, weight = (node + 1) / 2, weight / 2
    angle = 2 * unit - 1 if g == 0 else (1 + g * g - ((1 - g * g) / (1 - g + 2 * g * unit)) ** 2) / (2 * g)
    phi = (np.arange(azimuths) + .5) * 2 * math.pi / azimuths
    vertical = cosine * angle[:, None] + math.sqrt(max(0, 1 - cosine * cosine)) * np.sqrt(np.maximum(0, 1 - angle * angle))[:, None] * np.cos(phi)
    return vertical.ravel(), np.repeat(weight / azimuths, azimuths)


def hg_cdf(angle, g):
    if g == 0:
        return (angle + 1) / 2
    return (1 - g * g) / (2 * g) * (1 / np.sqrt(1 + g * g - 2 * g * angle) - 1 / (1 + g))


def hg_split_directions(g, cosine, count, azimuths):
    node, weight = quadrature(count)
    unit, weight = (node + 1) / 2, weight / 2
    phi_node, phi_weight = quadrature(azimuths)
    phi_unit, phi_weight = (phi_node + 1) / 2, phi_weight / 2
    horizon = math.sqrt(max(0, 1 - cosine * cosine))
    cuts = [0, float(hg_cdf(-horizon, g)), float(hg_cdf(horizon, g)), 1]
    directions, weights = [], []
    for a, b in zip(cuts, cuts[1:]):
        if b <= a:
            continue
        sample = a + (b - a) * unit
        angles = 2 * sample - 1 if g == 0 else (1 + g * g - ((1 - g * g) / (1 - g + 2 * g * sample)) ** 2) / (2 * g)
        for angle, w in zip(angles, weight):
            center = cosine * angle
            radius = horizon * math.sqrt(max(0, 1 - angle * angle))
            phi_horizon = math.acos(max(-1, min(1, -center / radius))) if radius > 1e-14 else (math.pi if center >= 0 else 0)
            for begin, end in [(0, phi_horizon), (phi_horizon, math.pi)]:
                if end <= begin:
                    continue
                directions.extend(center + radius * np.cos(begin + (end - begin) * phi_unit))
                weights.extend((b - a) * w * (end - begin) / math.pi * phi_weight)
    return np.array(directions), np.array(weights)


def second_collision_budget(optical, cosine, outgoing, weights):
    x = optical / cosine
    y = optical / np.maximum(abs(outgoing), 1e-6)
    up = outgoing < 0
    escaped = np.where(up, attenuation_mean(x + y), np.exp(-np.minimum(x, y)) * attenuation_mean(abs(x - y)))
    collision = np.maximum(attenuation_mean(np.array(x)) - escaped, 0)
    thin_up = y * (.5 - (2 * x + y) / 6 + (3 * x * x + 3 * x * y + y * y) / 24)
    thin_down = y * (.5 - (x + y) / 6 + (x * x + x * y + y * y) / 24)
    collision = np.where(x + y < .01, np.where(up, thin_up, thin_down), collision)
    return float(optical * np.dot(weights, collision))


@lru_cache(maxsize=4096)
def hg_hemisphere(cosine, g, count=128):
    if cosine < 0:
        return 1 - hg_hemisphere(-cosine, g, count)
    node, weight = quadrature(count)
    unit, weight = (node + 1) / 2, weight / 2
    horizon = math.sqrt(max(0, 1 - cosine * cosine))
    lower, upper = hg_cdf(-horizon, g), hg_cdf(horizon, g)
    unit = lower + (upper - lower) * unit
    angle = 2 * unit - 1 if g == 0 else (1 + g * g - ((1 - g * g) / (1 - g + 2 * g * unit)) ** 2) / (2 * g)
    vertical = cosine * angle
    radius = math.sqrt(max(0, 1 - cosine * cosine)) * np.sqrt(np.maximum(0, 1 - angle * angle))
    if cosine >= 1:
        return .5 if g == 0 else (1 + g) / (2 * g) - (1 - g * g) / (2 * g * math.sqrt(1 + g * g))
    threshold = np.divide(-vertical, radius, out=np.where(vertical >= 0, -np.ones_like(radius), np.ones_like(radius)), where=radius > 0)
    return float(1 - upper + (upper - lower) * np.dot(weight, np.arccos(np.clip(threshold, -1, 1)) / math.pi))


def two_stream_slab(optical, albedo, probability, beam_probability, cosine):
    optical = np.asarray(optical)
    a = 2 * (1 - albedo * probability)
    b = 2 * albedo * (1 - probability)
    k = math.sqrt(max(0, (a - b) * (a + b)))
    rate = 1 / cosine
    if k < 1e-8:
        integral = exponential_integral(rate, optical)
        z = rate * optical
        moment = np.where(z < .001, optical * optical * (.5 - z / 3 + z * z / 8 - z ** 3 / 30),
                          (-np.expm1(-z) - z * np.exp(-z)) / (rate * rate))
        denominator = 1 + a * optical
        reflected = albedo * ((1 - beam_probability) * integral + a * (optical * integral - moment)) / denominator
        transmitted = albedo * (beam_probability * integral + a * moment) / denominator
        return reflected, transmitted, b * optical / denominator, 1 / denominator
    denominator = k + a + (k - a) * np.exp(-2 * k * optical)
    reflected = albedo * (
        (b * beam_probability + (k + a) * (1 - beam_probability)) * exponential_integral(rate + k, optical) +
        ((k - a) * (1 - beam_probability) - b * beam_probability) * exponential_product(2 * k, rate + k, optical)) / denominator
    transmitted = albedo * (
        ((k + a) * beam_probability + b * (1 - beam_probability)) * exponential_product(k, rate, optical) +
        ((k - a) * beam_probability - b * (1 - beam_probability)) * np.exp(-k * optical) *
        exponential_integral(rate + k, optical)) / denominator
    reflection = b * -np.expm1(-2 * k * optical) / denominator
    transmission = 2 * k * np.exp(-k * optical) / denominator
    return reflected, transmitted, reflection, transmission


def two_stream_residual(optical, albedo, g, cosine, count=64):
    node, weights = quadrature(count)
    mu, weights = (node + 1) / 2, weights / 2
    phase = np.array([hg_hemisphere(value, g, count * 2) for value in mu])
    probability = float(np.dot(weights, phase))
    beam_probability = hg_hemisphere(cosine, g, count * 2)
    full_up, full_down, _, _ = two_stream_slab(optical, albedo, probability, beam_probability, cosine)
    top = optical * .5 * mu * mu
    depth = np.concatenate((top, optical - top))
    depth_weights = np.concatenate((optical * mu * weights, optical * mu * weights))
    _, upper_down, upper_reflection, _ = two_stream_slab(depth, albedo, probability, beam_probability, cosine)
    lower_up, _, lower_reflection, _ = two_stream_slab(optical - depth, albedo, probability, beam_probability, cosine)
    lower_up *= np.exp(-depth / cosine)
    denominator = 1 - upper_reflection * lower_reflection
    down = (upper_down + upper_reflection * lower_up) / (math.pi * denominator)
    up = (lower_up + lower_reflection * upper_down) / (math.pi * denominator)
    toward_top = np.exp(-depth[:, None] / mu)
    toward_bottom = np.exp(-(optical - depth[:, None]) / mu)
    high_up = 2 * math.pi * albedo * np.dot(depth_weights, np.sum(
        weights * toward_top * (down[:, None] * (1 - phase) + up[:, None] * phase), axis=1))
    high_down = 2 * math.pi * albedo * np.dot(depth_weights, np.sum(
        weights * toward_bottom * (down[:, None] * phase + up[:, None] * (1 - phase)), axis=1))
    births = 2 * math.pi * albedo * np.dot(depth_weights, down + up)
    high_absorption = (1 - albedo) * (births - high_up - high_down)
    outgoing, phase_weight = hg_directions(g, cosine, count * 2)
    upward = outgoing < 0
    single_up = albedo * np.sum(phase_weight[upward] * exponential_integral(1 / cosine + 1 / -outgoing[upward], optical))
    positive = outgoing[~upward]
    difference = np.abs(1 / positive - 1 / cosine)
    single_down = albedo * np.sum(phase_weight[~upward] * np.exp(-np.minimum(1 / positive, 1 / cosine) * optical) *
                                  exponential_integral(difference, optical))
    beam = cosine * math.exp(-optical / cosine)
    injected = albedo * cosine * -math.expm1(-optical / cosine)
    direct_absorption = (1 - albedo) * cosine * -math.expm1(-optical / cosine)
    single_absorption = (1 - albedo) * (injected - single_up - single_down)
    remaining = albedo * (injected - single_up - single_down)
    accounted = high_up + high_down + high_absorption
    scale = remaining / accounted if accounted > 0 else 0.0
    return {
        'optical': optical, 'albedo': albedo, 'g': g, 'cosine': cosine,
        'two_stream_up': float(full_up), 'two_stream_down': float(full_down + beam),
        'two_stream_absorption': float(cosine - full_up - full_down - beam),
        'single_up': float(single_up), 'single_down': float(single_down),
        'single_absorption': float(direct_absorption + single_absorption),
        'raw_higher_up': float(high_up), 'raw_higher_down': float(high_down),
        'raw_higher_absorption': float(high_absorption), 'remaining_after_single': float(remaining),
        'residual_scale': float(scale),
        'up': float(single_up + scale * high_up), 'down': float(beam + single_down + scale * high_down),
        'absorption': float(direct_absorption + single_absorption + scale * high_absorption),
        'raw_energy_ratio': float((beam + single_up + single_down + direct_absorption + single_absorption + accounted) / cosine),
        'normalized_energy_ratio': float((beam + single_up + single_down + direct_absorption + single_absorption + scale * accounted) / cosine),
    }


def producer_normalization(optical, albedo, g, cosine, depth_count=None, escape_count=8, theta_count=16, azimuths=16):
    cosine = 1.0 if cosine > .99999 else cosine
    if albedo <= 0:
        return 0.0
    if optical == 0:
        outgoing, weights = hg_split_directions(g, cosine, theta_count, azimuths)
        return float(np.dot(weights, .5 / np.maximum(abs(outgoing), 1e-6)))
    if depth_count is None:
        depth_count = 16 if optical > 16 else 8
    node, weight = quadrature(8)
    retention = sum(w * hg_hemisphere(mu, g, 16) for mu, w in zip((node + 1) / 2, weight / 2))
    probability = hg_hemisphere(cosine, g, 16)
    node, weight = quadrature(depth_count)
    unit, weight = (node + 1) / 2, weight / 2
    near = optical * .5 * unit * unit
    depth = np.concatenate((near, optical - near))
    depth_weights = np.tile(optical * unit * weight, 2)
    _, upper_down, upper_reflect, _ = two_stream_slab(depth, albedo, retention, probability, cosine)
    lower_up, _, lower_reflect, _ = two_stream_slab(optical - depth, albedo, retention, probability, cosine)
    lower_up *= np.exp(-depth / cosine)
    denominator = 1 - upper_reflect * lower_reflect
    down = (upper_down + upper_reflect * lower_up) / (math.pi * denominator)
    up = (lower_up + lower_reflect * upper_down) / (math.pi * denominator)
    node, weight = quadrature(escape_count)
    mu, weight = (node + 1) / 2, weight / 2
    phase = np.array([hg_hemisphere(value, g, 16) for value in mu])
    escaped = 2 * math.pi * np.dot(depth_weights, np.sum(weight * (
        np.exp(-depth[:, None] / mu) * (down[:, None] * (1 - phase) + up[:, None] * phase) +
        np.exp(-(optical - depth[:, None]) / mu) * (down[:, None] * phase + up[:, None] * (1 - phase))), axis=1))
    births = 2 * math.pi * np.dot(depth_weights, down + up)
    outgoing, weights = hg_split_directions(g, cosine, theta_count, azimuths)
    budget = second_collision_budget(optical, cosine, outgoing, weights)
    accounted = (1 - albedo) * births + albedo * escaped
    return albedo * budget / accounted if accounted > 0 else 0.0


@lru_cache(maxsize=8192)
def producer_grid_sample(x, y, width, height, albedo, g):
    optical = 160 * (x / (width - 1)) ** 4
    unit = 2 * y / (height - 2) - 1
    cosine = max(.001, unit * unit)
    return producer_normalization(optical, albedo, g, cosine)


def interpolated_normalization(optical, albedo, g, cosine, width, height):
    x = (optical / 160) ** .25 * (width - 1)
    y = (math.sqrt(cosine) + 1) * .5 * (height - 2)
    x0, y0 = int(math.floor(x)), int(math.floor(y))
    x1, y1 = min(width - 1, x0 + 1), min(height - 2, y0 + 1)
    first = (1 - (x - x0)) * producer_grid_sample(x0, y0, width, height, albedo, g) + (x - x0) * producer_grid_sample(x1, y0, width, height, albedo, g)
    second = (1 - (x - x0)) * producer_grid_sample(x0, y1, width, height, albedo, g) + (x - x0) * producer_grid_sample(x1, y1, width, height, albedo, g)
    return first * (1 - (y - y0)) + second * (y - y0)


def hemisphere_transmission(optical, cosine, g, count=8):
    probability = hg_hemisphere(cosine, g, 16)
    if optical <= 0:
        return probability
    direction, weight = hg_split_directions(g, cosine, count, count)
    mask = direction >= 0
    transmission = np.exp(-optical / np.maximum(direction[mask], 1e-6))
    normalization = np.sum(weight[mask])
    return float(probability * min(1, np.dot(weight[mask], transmission) / normalization)) if normalization > 0 else 0.0


def validation_anchors():
    cases = [('vacuum_normal', 0, 63, 0.0, 1.0, .99, .7),
             ('vacuum_horizon', 0, 32, 0.0, 0.0, .99, .7),
             ('grid_normal', 25, 63, 160 * (25 / 63) ** 4, 1.0, .99, .7),
             ('grid_horizon', 35, 32, 160 * (35 / 63) ** 4, 0.0, .99, .7),
             ('grid_isotropic', 35, 63, 160 * (35 / 63) ** 4, 1.0, 1.0, 0.0),
             ('grid_absorption', 25, 1, 160 * (25 / 63) ** 4, -1.0, 0.0, .7),
             ('direct_tau4', None, None, 4.0, 1.0, .99, .7),
             ('direct_tau16', None, None, 16.0, 1.0, 1.0, .7)]
    node, weight = quadrature(8)
    rows = []
    for name, x, y, optical, cosine, albedo, g in cases:
        retention = sum(w * hg_hemisphere(mu, g, 16) for mu, w in zip((node + 1) / 2, weight / 2))
        rows.append({'name': name, 'texel_x': x, 'texel_y': y, 'optical': optical, 'cosine': cosine,
                     'albedo': albedo, 'g': g, 'retention': float(retention),
                     'K': producer_normalization(optical, albedo, g, max(.001, abs(cosine))),
                     'H': hemisphere_transmission(optical, cosine, g),
                     'H_dense': hemisphere_transmission(optical, cosine, g, 64),
                     'P': hg_hemisphere(cosine, g, 16)})
    return rows


def validation_pole_neighborhood():
    first = np.nextafter(np.float32(1), np.float32(0))
    second = np.nextafter(first, np.float32(0))
    cosines = (1.0, float(first), float(second), float(np.float32(.999999)))
    rows = []
    for g in (0.0, .7, .95):
        for albedo in (.99, 1.0):
            for optical in (0.0, 1e-8, 1e-6, 160 / 63 ** 4, .001, 4.0):
                expected = producer_normalization(optical, albedo, g, 1.0)
                for cosine in cosines:
                    value = producer_normalization(optical, albedo, g, cosine)
                    rows.append({'g': g, 'albedo': albedo, 'optical': optical, 'cosine': cosine,
                                 'expected_K': expected, 'K': value, 'absolute_difference': abs(value - expected)})
    return rows


def ue_octave_slab(optical, albedo, g, cosine, angles=128, view_steps=0):
    # UE 5.8.4 VolumetricCloud.usf:374-428,1133-1147,1359-1434; no sky/ground/air.
    outgoing, angular_weight = hg_directions(g, cosine, angles)
    outgoing = outgoing.reshape(2 * angles, angles)[:, 0]
    hg_weight = angular_weight.reshape(2 * angles, angles).sum(axis=1)
    _, weight = quadrature(angles)
    isotropic_weight = np.tile(weight / 4, 2)
    up = outgoing < 0
    mu = abs(outgoing)
    parts = []
    for scattering, extinction, phase_blend in ((1.0, 1.0, 1.0), (.5, .5, .5), (.125, .125, .25)):
        phase_weight = phase_blend * hg_weight + (1 - phase_blend) * isotropic_weight
        beam_rate = extinction / cosine
        if view_steps:
            step = optical / view_steps
            view_depth = np.arange(view_steps)[:, None] * step
            depth = np.where(up, view_depth + .5 * step, optical - view_depth - .5 * step)
            source = np.exp(-view_depth / mu - beam_rate * depth)
            segment = mu * -np.expm1(-extinction * step / mu) / extinction
            flux = albedo * scattering * phase_weight * segment * source.sum(axis=0)
        else:
            rate = np.where(up, beam_rate + 1 / mu, abs(beam_rate - 1 / mu))
            scale = np.where(up, 1.0, np.exp(-np.minimum(beam_rate, 1 / mu) * optical))
            flux = albedo * scattering * phase_weight * scale * exponential_integral(rate, optical)
        parts.append({'R': float(flux[up].sum() / cosine), 'T_diffuse': float(flux[~up].sum() / cosine)})
    beam = math.exp(-optical / cosine)
    reflected = sum(part['R'] for part in parts)
    transmitted = beam + sum(part['T_diffuse'] for part in parts)
    single = parts[0]['R'] + parts[0]['T_diffuse']
    return {'R': reflected, 'T': transmitted, 'R_plus_T': reflected + transmitted,
            'direct_beam_T': beam, 'single_R': parts[0]['R'], 'single_T': beam + parts[0]['T_diffuse'],
            'diffuse_gain_over_single': (reflected + transmitted - beam) / single if single > 0 else 1.0,
            'octaves': parts, 'angles_per_hemisphere': angles, 'view_steps': view_steps}


def single_scattering_reference(optical, albedo, g, cosine):
    outgoing, weight = hg_split_directions(g, cosine, 64, 64)
    up = outgoing < 0
    inverse = 1 / np.maximum(abs(outgoing), 1e-12)
    rate = np.where(up, 1 / cosine + inverse, abs(1 / cosine - inverse))
    scale = np.where(up, 1.0, np.exp(-np.minimum(1 / cosine, inverse) * optical))
    escaped = albedo * weight * scale * exponential_integral(rate, optical) / cosine
    return {'R': float(escaped[up].sum()), 'T': float(escaped[~up].sum() + math.exp(-optical / cosine))}


def write_ue_octave_report(output, rows, thin):
    lines = ['# UE 5.8.4 cloud octave mathematics versus DOM and Sky closure',
             '', '**CPU source-mathematics simulation, not UE GPU measurements, performance, or final screenshots.**',
             'Reproduce with one BLAS thread: `python -B python/weather_cloud_reference.py --ue`.',
             'Infinite plane-parallel slab, black boundaries, unit beam, true HG g=.7; no sky, ground, atmosphere, local light, or emission.',
             'R/T divide by incident horizontal flux E*mu. UE has no physical absorption output; no inferred 1-R-T is labelled absorption.',
             '', '## Formula verified against installed source',
             'Source root: `D:/Program Files/Epic Games/UE_5.8/Engine/Shaders/Private/`.',
             '- `VolumetricCloud.usf:374-393`: scattering/extinction multipliers (1,.5,.125) for two extra octaves.',
             '- `VolumetricCloud.usf:413-428`: phase mixture weights (1,.5,.25) between HG(.7) and isotropic, not scaled HG g.',
             '- `VolumetricCloud.usf:745-751`: clamp only input contribution/occlusion/eccentricity factors; no energy-budget clamp.',
             '- `VolumetricCloud.usf:1133-1147`: ray-marched light transmission uses each octave extinction multiplier.',
             '- `VolumetricCloud.usf:1359,1400-1404,1432-1434`: all octaves share physical cumulative view transmission; only octave zero updates it. Each octave uses its own extinction within a single step.',
             '- `ParticipatingMediaCommon.ush:91-97`, `VolumetricCloud.usf:327-334,762-765`: combined sign convention gives physical forward HG for positive g.',
             '', 'With t measured downward in true extinction optical depth, q_m=omega*s_m*E*p_m*exp(-beta_m*t/mu_s).',
             'The continuous R_m is the upward angular integral of integral(q_m*exp(-t/abs(mu)) dt).',
             'The continuous T_m replaces view attenuation by exp(-(T-t)/mu), then adds true direct beam exp(-T/mu_s).',
             'Equivalently F(a,T)=(1-exp(-a*T))/a and G(a,b,T)=exp(-min(a,b)*T)*F(abs(a-b),T), with F(0,T)=T.',
             'R_m=(omega*s_m/mu_s)*integral_up[p_m*F(beta_m/mu_s+1/abs(mu),T) dOmega].',
             'T_m=(omega*s_m/mu_s)*integral_down[p_m*G(beta_m/mu_s,1/mu,T) dOmega]; total T adds exp(-T/mu_s).',
             'Finite view steps use exactly the shader recurrence with midpoint source, shared exp(-j*deltaTau/abs(mu)), and per-octave factor [1-exp(-beta_m*deltaTau/abs(mu))]/beta_m.',
             'Finite-step controls use exact slab shadow optical depth and N=96/192/384. They isolate view integration, not runtime adaptive sampling, blue noise, finite shadow marches, early termination, spherical geometry, or temporal reconstruction.',
             'The extinction floor 1e-6/m is inactive for these slabs interpreted as 1000m thick with extinction=T/1000m.',
             'The separate very-thin table keeps extinction=.002/m and reduces thickness, so that this floor remains inactive.',
             '', '## Independent comparison',
             'DOM: 128 ordinates/512 cells, true HG linear transport solved by matrix-free GMRES.',
             'Sky: high-quality energy-normalized residual closure, before finite producer/LUT errors.',
             'UE: continuum source formula, angular quadrature 128 nodes per hemisphere and 128 azimuths; doubled angular check recorded per case.',
             '', '| omega | mu | tau | DOM R/T | UE R/T | UE R+T | Sky R/T | UE max R/T error | Sky max R/T error |',
             '|---:|---:|---:|---|---|---:|---|---:|---:|']
    for row in rows:
        if row['albedo'] == .99 or (row['optical'] == 4 and row['cosine'] == 1):
            d, u, s = row['dom'], row['ue'], row['sky']
            lines.append(f'| {row["albedo"]:g} | {row["cosine"]:.6f} | {row["optical"]:g} | {d["R"]:.6f}/{d["T"]:.6f} | '
                         f'{u["R"]:.6f}/{u["T"]:.6f} | {u["R_plus_T"]:.6f} | {s["R"]:.6f}/{s["T"]:.6f} | '
                         f'{row["ue_max_rt_error"]:.4%} | {row["sky_max_rt_error"]:.4%} |')
    ue_errors = [row['ue_max_rt_error'] for row in rows]
    sky_errors = [row['sky_max_rt_error'] for row in rows]
    lines += ['', f'Cases: {len(rows)}. All DOM solves converged: {all(row["dom"]["converged"] for row in rows)}.',
              f'UE max/mean absolute R/T allocation error: {max(ue_errors):.6%} / {np.mean(ue_errors):.6%}.',
              f'Sky max/mean absolute R/T allocation error: {max(sky_errors):.6%} / {np.mean(sky_errors):.6%}.',
              f'Sky has lower max(R,T) error in {sum(s < u for s, u in zip(sky_errors, ue_errors))}/{len(rows)} cases.',
              f'Max UE 128-to-256 angular refinement difference: {max(row["ue_angular_refinement"] for row in rows):.10g}.',
              f'Max DOM 64-ordinate/256-cell to 128-ordinate/512-cell refinement difference: {max(row["dom_refinement"] for row in rows):.8%}.',
              f'UE octave zero versus independent HG-CDF angular quadrature and analytic single-scattering depth integral: max absolute R/T difference {max(row["single_analytic_error"] for row in rows):.10g}.',
              '', 'These values assess the specified .5/.5/.5 two-octave material only; they do not rank all UE materials or prove heterogeneous-cloud accuracy.',
              'Exposure or light-intensity compensation cannot turn either approximation into a physical reference; this comparison does not evaluate optimized UE artistic settings or complete cloud image quality.',
              '', '## Finite view-step deviation from continuous formula',
              '| view steps | maximum absolute R/T difference | octave-zero difference from analytic single |', '|---:|---:|---:|']
    for steps in (96, 192, 384):
        error = max(max(abs(row[f'ue_{steps}'][key] - row['ue'][key]) for key in ('R', 'T')) for row in rows)
        single_error = max(max(abs(row[f'ue_{steps}']['single_' + key] - row['single_reference'][key]) for key in ('R', 'T')) for row in rows)
        lines.append(f'| {steps} | {error:.8%} | {single_error:.8%} |')
    lines += ['', 'Selected finite-step convergence (omega=.99):',
              '| tau | mu | continuous R/T | 96 steps R/T | 384 steps R/T | 1536 steps R/T |',
              '|---:|---:|---|---|---|---|']
    for row in rows:
        if 'ue_1536' in row:
            values = [f'{row[key]["R"]:.7f}/{row[key]["T"]:.7f}' for key in ('ue', 'ue_96', 'ue_384', 'ue_1536')]
            lines.append(f'| {row["optical"]:g} | {row["cosine"]:.7f} | ' + ' | '.join(values) + ' |')
    lines += ['', '## Conservative thin slabs (omega=1, mu=1)',
              '| tau | UE R+T | extra-octave escaping flux |', '|---:|---:|---:|']
    for row in thin:
        value = row['ue']
        extra = sum(part['R'] + part['T_diffuse'] for part in value['octaves'][1:])
        lines.append(f'| {row["optical"]:g} | {value["R_plus_T"]:.10f} | {extra:.10g} |')
    lines += ['', 'UE extra-octave source has a first-order optical-thickness term while its extinction floor is inactive. R+T above one in a passive black-boundary conservative slab is escaped-energy excess, not negative physical absorption.',
              'Conversely, energy closure alone does not prove Sky angular accuracy: the independent DOM comparison above still measures its directional allocation error.']
    (output / 'weather-cloud-ue-comparison.md').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def solve_gmres(apply, right, restart=32, maximum=512, tolerance=2e-11):
    solution = np.zeros_like(right)
    right_norm = np.linalg.norm(right)
    if right_norm == 0:
        return solution, 0, 0.0, True
    iterations = 0
    relative = 1.0
    while iterations < maximum:
        residual = right - apply(solution)
        norm = np.linalg.norm(residual)
        relative = norm / right_norm
        if relative <= tolerance:
            return solution, iterations, relative, True
        count = min(restart, maximum - iterations)
        basis = np.zeros((right.size, count + 1))
        upper = np.zeros((count + 1, count))
        rotation_cosine = np.zeros(count)
        rotation_sine = np.zeros(count)
        target = np.zeros(count + 1)
        target[0] = norm
        basis[:, 0] = residual / norm
        used = 0
        for column in range(count):
            direction = apply(basis[:, column])
            for _ in range(2):
                projection = basis[:, :column + 1].T @ direction
                upper[:column + 1, column] += projection
                direction -= basis[:, :column + 1] @ projection
            upper[column + 1, column] = np.linalg.norm(direction)
            if upper[column + 1, column] > 1e-15:
                basis[:, column + 1] = direction / upper[column + 1, column]
            for previous in range(column):
                top, bottom = upper[previous:previous + 2, column].copy()
                upper[previous, column] = rotation_cosine[previous] * top + rotation_sine[previous] * bottom
                upper[previous + 1, column] = -rotation_sine[previous] * top + rotation_cosine[previous] * bottom
            length = math.hypot(upper[column, column], upper[column + 1, column])
            if length <= 1e-30:
                return solution, iterations, relative, False
            rotation_cosine[column] = upper[column, column] / length
            rotation_sine[column] = upper[column + 1, column] / length
            upper[column, column] = length
            upper[column + 1, column] = 0
            target[column + 1] = -rotation_sine[column] * target[column]
            target[column] *= rotation_cosine[column]
            used = column + 1
            iterations += 1
            if abs(target[column + 1]) / right_norm <= tolerance:
                break
        coefficients = np.linalg.solve(upper[:used, :used], target[:used])
        solution += basis[:, :used] @ coefficients
    relative = np.linalg.norm(right - apply(solution)) / right_norm
    return solution, iterations, float(relative), relative <= tolerance


def discrete_ordinate_slab(optical, albedo, g, cosine, cells=128, angles=32):
    # Axisymmetric HG Legendre transport is independent of the residual closure.
    mu, weight = quadrature(angles)
    polynomials = np.polynomial.legendre.legvander(mu, angles - 1)
    coefficients = (2 * np.arange(angles) + 1) * g ** np.arange(angles)
    phase = (polynomials * coefficients) @ polynomials.T
    kernel = .5 * phase * weight
    beam_polynomials = np.polynomial.legendre.legvander(cosine, angles - 1)[0]
    beam_phase = polynomials @ (coefficients * beam_polynomials)
    step = optical / cells
    transmission = np.exp(-step / abs(mu))
    mean = attenuation_mean(step / abs(mu))
    half = angles // 2

    def transport(source, boundaries=False):
        average = np.empty_like(source)
        incoming = np.zeros(half)
        for cell in range(cells):
            value = source[cell, half:]
            difference = incoming - value
            average[cell, half:] = value + difference * mean[half:]
            incoming = value + difference * transmission[half:]
        lower = incoming
        incoming = np.zeros(half)
        for cell in range(cells - 1, -1, -1):
            value = source[cell, :half]
            difference = incoming - value
            average[cell, :half] = value + difference * mean[:half]
            incoming = value + difference * transmission[:half]
        return (average, incoming, lower) if boundaries else average

    beam = np.exp(-np.arange(cells) * step / cosine) * attenuation_mean(np.array(step / cosine))
    right = albedo * beam[:, None] * beam_phase / (4 * math.pi)
    diagonal = 1 - albedo * np.diag(kernel) * (1 - mean)

    def apply(flat):
        source = flat.reshape(cells, angles)
        return ((source - albedo * (transport(source) @ kernel.T)) / diagonal).ravel()

    source, iterations, residual, converged = solve_gmres(apply, (right / diagonal).ravel())
    source = source.reshape(cells, angles)
    average, upper, lower = transport(source, True)
    reflected = 2 * math.pi * np.dot(weight[:half] * -mu[:half], upper)
    transmitted = 2 * math.pi * np.dot(weight[half:] * mu[half:], lower) + cosine * math.exp(-optical / cosine)
    absorbed = (1 - albedo) * (cosine * -math.expm1(-optical / cosine) + 2 * math.pi * step * np.sum(average * weight))
    phase_valid = bool(phase.min() >= -1e-12 and beam_phase.min() >= -1e-12)
    return {'cells': cells, 'angles': angles, 'iterations': iterations, 'relative_residual': float(residual),
            'converged': bool(converged), 'phase_valid': phase_valid, 'phase_minimum': float(phase.min()),
            'beam_phase_minimum': float(beam_phase.min()),
            'phase_normalization_error': float(np.max(abs(np.sum(kernel, axis=1) - 1))),
            'source_minimum': float(source.min()), 'R': float(reflected / cosine),
            'T': float(transmitted / cosine), 'A': float(absorbed / cosine),
            'energy_error': float((reflected + transmitted + absorbed) / cosine - 1)}


def write_dom_report(output, rows):
    coarse, fine = rows[0]['coarse'], rows[0]['fine']
    lines = ['Independent HG discrete-ordinate slab transport versus residual closure',
             f'Reproduce (single BLAS thread): python python/weather_cloud_reference.py --dom --cells {coarse["cells"]} --angles {coarse["angles"]}',
             'Unit normal beam illuminance; flux fractions divide by incident horizontal flux mu.',
             'Black boundaries; full true HG Legendre angular coupling; exact cell-constant-source ray integration.',
             f'Coarse {coarse["angles"]} ordinates/{coarse["cells"]} cells; fine {fine["angles"]} ordinates/{fine["cells"]} cells; Legendre order = ordinates - 1.',
             'Matrix-free GMRES solves the linear RTE; refinement doubles cells and ordinates.',
             'Closure preserves total energy by construction. These errors measure R/T/A allocation against independent RTE.',
             'Scope: g=0/.7, omega=.95/1, optical thickness=.1/1/4/16, mu=.2/1. g=.95 is not certified.',
             '', 'g omega mu tau DOM_R DOM_T DOM_A closure_R closure_T closure_A max_allocation_error refinement_error']
    for row in rows:
        fine, closure = row['fine'], row['closure']
        lines.append(f'{row["g"]:.1f} {row["albedo"]:.2f} {row["cosine"]:.1f} {row["optical"]:g} '
                     f'{fine["R"]:.8f} {fine["T"]:.8f} {fine["A"]:.8f} '
                     f'{closure["R"]:.8f} {closure["T"]:.8f} {closure["A"]:.8f} '
                     f'{row["allocation_error"]:.8f} {row["refinement_error"]:.8f}')
    lines += ['', f'Maximum allocation error: {max(row["allocation_error"] for row in rows):.8%}',
              f'Maximum DOM refinement difference: {max(row["refinement_error"] for row in rows):.8%}',
              f'Maximum fine DOM energy error: {max(abs(row["fine"]["energy_error"]) for row in rows):.12g}',
              f'All DOM solves converged: {all(row[quality]["converged"] for row in rows for quality in ("coarse", "fine"))}',
              f'All angular kernels and beam sources nonnegative: {all(row[quality]["phase_valid"] for row in rows for quality in ("coarse", "fine"))}',
              'This homogeneous plane-parallel test does not validate cloud-edge geometry, 3D shadows, or heterogeneous density.']
    (output / 'weather-cloud-dom.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def write_validation_report(output, rows):
    lines = [
        'Weather cloud scattering: independent offline numerical report',
        'Reproduce: python python/weather_cloud_reference.py --lut',
        'Reference: double precision, homogeneous plane-parallel gray cloud, black ground, unit beam illuminance.',
        'Closure: normalized HG hemispheres, positive two-stream transport, true Beer direct beam and true single scattering.',
        'High-order source is normalized to the power remaining after the true single-scattering event.',
        'This is our energy-normalized residual closure, not the UE implementation or an exact anisotropic RTE solution.',
        '',
        'Q = omega * (first-scattering injected power - true single-scattering escaped power)',
        'A_high = (1 - omega) * (high-order birth power - high-order escaped power)',
        'K = Q / (R_high + T_high + A_high)',
        'The actual view transmittance, atmospheric beam and first-order phase remain unchanged.',
        '',
        'Cases: g=.7/.95; omega=.95/1; mu=.001/.01/.05/.2/1; optical thickness=.001/.01/.1/1/4/16/100/160.',
        f'Case count: {len(rows)}',
        f'Maximum normalized reference energy residual: {max(abs(r["normalized_energy_ratio"] - 1) for r in rows):.12g}',
        f'K range at these positive-optical-depth reference anchors: {min(r["residual_scale"] for r in rows):.9g} .. {max(r["residual_scale"] for r in rows):.9g}',
        '',
        'Producer: horizon-split HG CDF quadrature (16 nodes per segment, 16 azimuth nodes per arc).',
        'Higher source: 16 depth nodes, or 32 above optical thickness 16; eight positive escape directions.',
        'The following energy errors hold the dense reference field shape fixed and isolate K/quadrature/interpolation.',
        'They are not a substitute for production shader and heterogeneous-cloud validation.',
    ]
    for name in ['producer_16', 'lut_64x32', 'lut_64x64']:
        error = name + '_estimated_energy_error'
        row = max(rows, key=lambda value: abs(value[error]))
        lines.append(f'{name}: max estimated |energy error|={abs(row[error]):.6%}; T={row["optical"]}, omega={row["albedo"]}, g={row["g"]}, mu={row["cosine"]}')
    lines += ['', 'LUT layout: T=160*u^4; signed mu=sign(2v-1)*(2v-1)^2; one metadata row; |mu| >= .001.',
              'Thin-limit note: finite quadrature has bounded paths and an O(density^2) higher-order term.',
              'The mathematical infinite slab with continuous grazing angles has a logarithmic thin-limit correction.',
              'A future geometric finite-chord model should replace this local slab approximation for cloud edges.',
              '', 'Dense residual-closure flux fractions (R, T, A divided by incident horizontal flux):', 'g omega mu optical R T A']
    for row in rows:
        if row['cosine'] in (.05, 1) and row['optical'] in (.1, 1, 4, 16, 100):
            mu = row['cosine']
            lines.append(f'{row["g"]} {row["albedo"]} {mu} {row["optical"]} {row["up"]/mu:.8f} {row["down"]/mu:.8f} {row["absorption"]/mu:.8f}')
    lines += ['', 'Primary references and independently inspected implementation:',
              'https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-clouds-reference?application_version=4.27',
              'https://fpsunflower.github.io/ckulla/data/oz_volumes.pdf',
              'Local UE 5.8.4: Engine/Shaders/Private/VolumetricCloud.usf (octave coefficients, phase blend, ground lighting).',
              'UE uses art-directed octave attenuation; its source does not provide this residual energy normalization.',
              'Ground illumination is separate from the black-ground air/cloud transport closures.']
    (output / 'weather-cloud-validation.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=Path(__file__).resolve().parents[1] / 'cmake-build-debug')
    parser.add_argument('--cells', type=int, default=128)
    parser.add_argument('--angles', type=int, default=32)
    parser.add_argument('--two-stream', action='store_true', help='evaluate the energy-normalized residual closure for anisotropic clouds')
    parser.add_argument('--producer', action='store_true', help='compare the bounded LUT producer quadrature with the high-quality residual reference')
    parser.add_argument('--lut', action='store_true', help='also compare 64x32 and 64x64 fourth-power optical/signed-square cosine LUTs')
    parser.add_argument('--dom', action='store_true', help='compare R/T/A allocation with independent full HG discrete-ordinate transport')
    parser.add_argument('--anchors', action='store_true', help='write eight direct shader/LUT K, hemisphere-transmission and retention anchors')
    parser.add_argument('--ue', action='store_true', help='compare UE 5.8.4 two-octave source mathematics with DOM; not GPU measurements')
    args = parser.parse_args()
    if args.cells < 8 or args.cells > 1024 or args.angles < 4 or args.angles > 128:
        print('Error: cells must be in [8, 1024] and angles in [4, 128].', file=sys.stderr)
        return 1
    output = args.output_dir.resolve()
    if output.exists() and not output.is_dir():
        print(f'Error: output directory is not a directory: {output}', file=sys.stderr)
        return 1
    if args.ue:
        rows = []
        for albedo in (.95, .99, 1.0):
            for cosine in (.2, math.sin(math.radians(55)), 1.0):
                for optical in (.1, 1.0, 1.65, 4.0, 16.0):
                    dom = discrete_ordinate_slab(optical, albedo, .7, cosine, 512, 128)
                    dom_coarse = discrete_ordinate_slab(optical, albedo, .7, cosine, 256, 64)
                    residual = two_stream_residual(optical, albedo, .7, cosine)
                    sky = {'R': residual['up'] / cosine, 'T': residual['down'] / cosine}
                    ue = ue_octave_slab(optical, albedo, .7, cosine)
                    single = single_scattering_reference(optical, albedo, .7, cosine)
                    refined = ue_octave_slab(optical, albedo, .7, cosine, angles=256)
                    row = {'optical': optical, 'albedo': albedo, 'g': .7, 'cosine': cosine,
                           'dom': dom, 'sky': sky, 'ue': ue,
                           'single_reference': single,
                           'single_analytic_error': max(abs(ue['single_' + key] - single[key]) for key in sky),
                           'ue_max_rt_error': max(abs(dom[key] - ue[key]) for key in sky),
                           'sky_max_rt_error': max(abs(dom[key] - sky[key]) for key in sky),
                           'dom_refinement': max(abs(dom[key] - dom_coarse[key]) for key in sky),
                           'ue_angular_refinement': max(abs(refined[key] - ue[key]) for key in sky)}
                    for steps in (96, 192, 384):
                        row[f'ue_{steps}'] = ue_octave_slab(optical, albedo, .7, cosine, view_steps=steps)
                    if albedo == .99 and ((optical == 1.65 and .81 < cosine < .82) or (optical == 4 and cosine == 1)):
                        row['ue_1536'] = ue_octave_slab(optical, albedo, .7, cosine, view_steps=1536)
                    rows.append(row)
                    print(f'omega={albedo:g} mu={cosine:.6g} tau={optical:g} '
                          f'DOM={dom["R"]:.6f}/{dom["T"]:.6f} UE={ue["R"]:.6f}/{ue["T"]:.6f} '
                          f'Sky={sky["R"]:.6f}/{sky["T"]:.6f}', flush=True)
        thin = [{'optical': optical, 'ue': ue_octave_slab(optical, 1.0, .7, 1.0)} for optical in (1e-4, .001, .01)]
        output.mkdir(parents=True, exist_ok=True)
        path = output / 'weather-cloud-ue-comparison.json'
        vacuum = ue_octave_slab(0.0, .99, .7, .2)
        absorption = ue_octave_slab(1.0, 0.0, .7, .2)
        checks = {'vacuum_R': vacuum['R'], 'vacuum_T': vacuum['T'],
                  'pure_absorption_R': absorption['R'], 'pure_absorption_T': absorption['T'],
                  'pure_absorption_expected_T': math.exp(-5)}
        path.write_text(json.dumps({'rows': rows, 'thin': thin, 'normalization_checks': checks}, indent=2) + '\n', encoding='utf-8')
        write_ue_octave_report(output, rows, thin)
        print(f'Results written to {path}')
        normalization_valid = vacuum['R'] == 0 and vacuum['T'] == 1 and absorption['R'] == 0 and abs(absorption['T'] - math.exp(-5)) < 1e-12
        return 0 if normalization_valid and all(row['dom']['converged'] and row['dom']['phase_valid'] and row['single_analytic_error'] < 1e-6 for row in rows) else 1
    if args.anchors:
        rows = validation_anchors()
        output.mkdir(parents=True, exist_ok=True)
        path = output / 'weather-cloud-anchors.json'
        path.write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
        pole = validation_pole_neighborhood()
        (output / 'weather-cloud-pole-regression.json').write_text(json.dumps(pole, indent=2) + '\n', encoding='utf-8')
        for row in rows:
            print(f'{row["name"]}: tau={row["optical"]:.10g} mu={row["cosine"]:g} omega={row["albedo"]:g} g={row["g"]:g} '
                  f'K={row["K"]:.10g} H={row["H"]:.10g} p={row["retention"]:.10g} P={row["P"]:.10g}')
        print(f'Results written to {path}')
        error = max(row['absolute_difference'] for row in pole)
        print(f'Pole-neighborhood regression: {len(pole)} cases, maximum absolute K difference {error:.10g}')
        return 0 if error <= 1e-12 else 1
    if args.dom:
        if args.angles % 2 != 0 or args.angles > 64 or args.cells > 512:
            print('Error: DOM needs even angles <= 64 and cells <= 512, allowing a doubled refinement.', file=sys.stderr)
            return 1
        rows = []
        for g in (0.0, .7):
            for albedo in (.95, 1.0):
                for cosine in (.2, 1.0):
                    for optical in (.1, 1.0, 4.0, 16.0):
                        coarse = discrete_ordinate_slab(optical, albedo, g, cosine, args.cells, args.angles)
                        fine = discrete_ordinate_slab(optical, albedo, g, cosine, args.cells * 2, args.angles * 2)
                        residual = two_stream_residual(optical, albedo, g, cosine)
                        closure = {key: residual[field] / cosine for key, field in (('R', 'up'), ('T', 'down'), ('A', 'absorption'))}
                        error = max(abs(fine[key] - closure[key]) for key in closure)
                        refinement = max(abs(fine[key] - coarse[key]) for key in closure)
                        rows.append({'optical': optical, 'albedo': albedo, 'g': g, 'cosine': cosine,
                                     'coarse': coarse, 'fine': fine, 'closure': closure,
                                     'allocation_error': error, 'refinement_error': refinement})
                        print(f'g={g:g} omega={albedo:g} mu={cosine:g} tau={optical:g} '
                              f'RTE R/T/A={fine["R"]:.6f}/{fine["T"]:.6f}/{fine["A"]:.6f} '
                              f'closure error={error:.4%} refinement={refinement:.4%} '
                              f'iterations={fine["iterations"]} converged={fine["converged"]}', flush=True)
        output.mkdir(parents=True, exist_ok=True)
        path = output / 'weather-cloud-dom.json'
        path.write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
        write_dom_report(output, rows)
        print(f'Results written to {path}', flush=True)
        return 0 if all(row[quality]['converged'] and row[quality]['phase_valid'] for row in rows for quality in ('coarse', 'fine')) else 1
    if args.two_stream or args.producer or args.lut:
        rows = [two_stream_residual(optical, albedo, g, cosine)
                for g in (.7, .95) for albedo in (.95, 1.0)
                for cosine in (.001, .01, .05, .2, 1.0) for optical in (.001, .01, .1, 1.0, 4.0, 16.0, 100.0, 160.0)]
        output.mkdir(parents=True, exist_ok=True)
        if args.producer or args.lut:
            for row in rows:
                for count in (16, 32, 64):
                    value = producer_normalization(row['optical'], row['albedo'], row['g'], row['cosine'], theta_count=count)
                    row[f'producer_{count}'] = value
                    row[f'producer_{count}_relative_error'] = value / row['residual_scale'] - 1
                    row[f'producer_{count}_estimated_energy_error'] = row[f'producer_{count}_relative_error'] * row['remaining_after_single'] / row['cosine']
                print(row['optical'], row['albedo'], row['g'], row['cosine'], row['producer_16_relative_error'])
        if args.lut:
            for row in rows:
                for height in (32, 64):
                    value = interpolated_normalization(row['optical'], row['albedo'], row['g'], row['cosine'], 64, height)
                    relative = value / row['residual_scale'] - 1
                    row[f'lut_64x{height}'] = value
                    row[f'lut_64x{height}_relative_error'] = relative
                    row[f'lut_64x{height}_estimated_energy_error'] = relative * row['remaining_after_single'] / row['cosine']
        path = output / ('weather-cloud-lut.json' if args.lut else 'weather-cloud-producer.json' if args.producer else 'weather-cloud-two-stream.json')
        path.write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
        if args.lut:
            write_validation_report(output, rows)
        print(f'Residual scale range: {min(row["residual_scale"] for row in rows):.6f} .. {max(row["residual_scale"] for row in rows):.6f}')
        print(f'Maximum raw energy error: {max(abs(row["raw_energy_ratio"] - 1) for row in rows):.6%}')
        print(f'Maximum normalized energy error: {max(abs(row["normalized_energy_ratio"] - 1) for row in rows):.6%}')
        print(f'Results written to {path}')
        return 0
    rows = []
    for albedo in (0.0, .5, .95, 1.0):
        for optical in (0.0, .0001, .001, .01, .1, 1.0, 4.0, 16.0):
            row = evaluate(optical, albedo, cells=args.cells, angles=args.angles)
            rows.append(row)
            print(f'tau={optical:g} albedo={albedo:g} energy reference={row["reference"]["accounted_energy"]:.8f}'
                  f' UE-shape={row["octave_ue_shape"]["accounted_energy"]:.8f}'
                  f' two-direction={row["octave_two_direction"]["accounted_energy"]:.8f}'
                  f' angular={row["octave_angular"]["accounted_energy"]:.8f}', flush=True)
    ground = [evaluate(optical, .95, ground_albedo, lights=((1.0, .5),), cells=args.cells, angles=args.angles)
              for optical in (.1, 1.0, 4.0) for ground_albedo in (.2, .8)]
    convergence = [evaluate(optical, .95, cells=args.cells * 2, angles=args.angles * 2)
                   for optical in (.1, 1.0, 4.0, 16.0)]
    output.mkdir(parents=True, exist_ok=True)
    path = output / 'weather-cloud-reference.json'
    path.write_text(json.dumps({'cells': args.cells, 'angles': args.angles, 'slabs': rows,
                               'ground': ground, 'convergence': convergence}, indent=2) + '\n', encoding='utf-8')
    print(f'Results written to {path}', flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
