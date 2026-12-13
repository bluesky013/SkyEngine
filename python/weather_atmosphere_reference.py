"""Offline double-precision clear-air isotropic transport validation (requires NumPy).

No GPU shader is imported. The reference checks the chosen isotropic closure, not
path-traced physical truth. Coefficients use unit directional illuminance, black
ground, and the SkyEngine Earth sample's meter-based optical parameters.
"""
import argparse
import json
import math
import sys
import time
from pathlib import Path

import numpy as np
from numpy.polynomial.legendre import leggauss

R = 6360000.0
H = 80000.0
RAY = np.array([5.8e-6, 13.5e-6, 33.1e-6])
HR = 8000.0
MS, MA, HM = 3e-6, 1e-6, 1200.0
DEFAULT_OUTPUT_DIR = Path(__file__).resolve().parents[1] / 'cmake-build-debug'
REFERENCE_FILE = 'atmosphere-multiple-reference.json'
COMPARISON_FILE = 'atmosphere-multiple-low-quadrature.json'


def altitude(p):
    return np.linalg.norm(p + np.array([0.0, R, 0.0]), axis=-1) - R


def coefficients(h):
    h = np.maximum(h, 0.0)
    ray = np.exp(-h[..., None] / HR) * RAY
    mie = np.exp(-h[..., None] / HM)
    return ray + MS * mie, ray + (MS + MA) * mie


def bounds(origin, directions):
    oc = origin + np.array([0.0, R, 0.0])
    b = np.sum(oc * directions, axis=-1)
    c = np.sum(origin * origin, axis=-1) + 2.0 * R * origin[..., 1]
    top = -b + np.sqrt(np.maximum(0, b * b - c + H * (2 * R + H)))
    disc = b * b - c
    ground = -b - np.sqrt(np.maximum(disc, 0.0))
    hit = (b < 0) & (disc >= 0) & (ground >= -1e-7)
    return np.where(hit, np.minimum(top, np.maximum(ground, 0.0)), top), hit


def direct_sun(points, light, count=128, density=1.0):
    flat = points.reshape(-1, 3)
    out = np.empty_like(flat)
    edges = np.linspace(0, 1, count + 1) ** 2
    for begin in range(0, len(flat), 256):
        p = flat[begin:begin + 256]
        length, ground = bounds(p, light)
        dt = length[:, None] * np.diff(edges)
        t = length[:, None] * ((edges[1:] + edges[:-1]) * .5)
        h = altitude(p[:, None, :] + t[..., None] * light)
        _, ext = coefficients(h)
        tau = np.sum(ext * dt[..., None], axis=1) * density
        out[begin:begin + len(p)] = np.where(ground[:, None], 0.0, np.exp(-tau))
    return out.reshape(points.shape)


def make_transmittance_lut():
    x, y = np.meshgrid(np.linspace(0, 1, 256), np.linspace(0, 1, 64))
    horizon = math.sqrt(H * (2 * R + H))
    rho = horizon * y
    height = rho * rho / (np.sqrt(rho * rho + R * R) + R)
    distance = (H - height) * (1 - x) + (rho + horizon) * x
    mu = np.divide((H - height) * (2 * R + H + height) - distance * distance,
                   2 * (R + height) * distance, out=np.ones_like(distance), where=distance > 1e-6)
    mu = np.clip(mu, -1, 1)
    edges = np.linspace(0, 1, 65) ** 2
    tau = np.zeros(x.shape + (3,))
    for i in range(64):
        t = distance * ((edges[i] + edges[i + 1]) * .5)
        py = height + mu * t
        px = np.sqrt(np.maximum(0, 1 - mu * mu)) * t
        h = np.sqrt(px * px + (py + R) ** 2) - R
        _, ext = coefficients(h)
        tau += ext * (distance * (edges[i + 1] - edges[i]))[..., None]
    return np.minimum(tau, 80).astype(np.float16).astype(np.float64)


def cached_sun(points, light, lut):
    _, ground = bounds(points, light)
    oc = points + np.array([0.0, R, 0.0])
    b = np.sum(oc * light, axis=-1)
    c = np.sum(points * points, axis=-1) + 2 * R * points[..., 1]
    distance = -b + np.sqrt(np.maximum(0, b * b - c + H * (2 * R + H)))
    h = np.clip(altitude(points), 0, H)
    rho = np.sqrt(h * (2 * R + h))
    horizon = math.sqrt(H * (2 * R + H))
    u = np.clip((distance - (H - h)) / np.maximum(rho + horizon - (H - h), 1e-12), 0, 1) * 255
    v = np.clip(rho / horizon, 0, 1) * 63
    x, y = np.floor(u).astype(int), np.floor(v).astype(int)
    xx, yy = np.minimum(x + 1, 255), np.minimum(y + 1, 63)
    fx, fy = (u - x)[..., None], (v - y)[..., None]
    tau = (lut[y, x] * (1 - fx) + lut[y, xx] * fx) * (1 - fy) + (lut[yy, x] * (1 - fx) + lut[yy, xx] * fx) * fy
    return np.where(ground[..., None], 0.0, np.exp(-tau))


def directions(height, count):
    nmu, nphi = {32: (8, 2), 512: (16, 16), 2048: (32, 32)}[count]
    node, weight = leggauss(nmu)
    split = -math.sqrt(height * (2 * R + height)) / (R + height)
    yy, ww = [], []
    for a, b in [(-1, split), (split, 1)]:
        yy.extend((a + b) / 2 + (b - a) / 2 * node)
        ww.extend((b - a) / 2 * weight)
    y = np.repeat(yy, nphi)
    # Reflection about the sun/up plane makes the other two azimuths redundant.
    phi_values = np.array([math.pi / 4, 3 * math.pi / 4]) if count == 32 else (np.arange(nphi) + .5) * 2 * math.pi / nphi
    phi = np.tile(phi_values, 2 * nmu)
    weights = np.repeat(ww, nphi) / (2 * nphi)
    radius = np.sqrt(np.maximum(0, 1 - y * y))
    return np.stack((radius * np.cos(phi), y, radius * np.sin(phi)), axis=-1), weights


def evaluate(height, mu, count=512, steps=128, sun_steps=128, lut=None, density=1.0):
    origin = np.array([0.0, height, 0.0])
    light = np.array([math.sqrt(max(0, 1 - mu * mu)), mu, 0.0])
    dirs, weights = directions(height, count)
    length, _ = bounds(origin, dirs)
    edges = np.linspace(0, 1, steps + 1) ** 2
    dt = length[:, None] * np.diff(edges)
    mid = length[:, None] * ((edges[1:] + edges[:-1]) * .5)
    points = origin + dirs[:, None, :] * mid[..., None]
    scattering, extinction = coefficients(altitude(points))
    scattering *= density
    extinction *= density
    optical = extinction * dt[..., None]
    throughput = np.exp(-(np.cumsum(optical, axis=1) - optical))
    integrated = np.divide(-np.expm1(-optical), extinction, out=np.broadcast_to(dt[..., None], optical.shape).copy(), where=extinction > 0)
    kernel = throughput * integrated * scattering
    transmission = direct_sun(points, light, sun_steps, density) if lut is None else cached_sun(points, light, lut)
    first = np.sum(np.sum(kernel * transmission / (4 * math.pi), axis=1) * weights[:, None], axis=0)
    fraction = np.sum(np.sum(kernel, axis=1) * weights[:, None], axis=0)
    response = first / np.maximum(1 - fraction, 1e-4)
    return {'first': first.tolist(), 'fraction': fraction.tolist(), 'response': response.tolist()}


def compare_current(height, mu, reference, lut):
    current = evaluate(height, mu, count=32, steps=24, lut=lut)
    current['relative_error'] = (np.array(current['response']) / reference - 1).tolist()
    x = (np.sign(mu) * np.sqrt(abs(mu)) + 1) * .5 * 31
    y = np.sqrt(height / H) * 31
    x0, y0 = int(np.floor(x)), int(np.floor(y))
    x1, y1 = min(x0 + 1, 31), min(y0 + 1, 31)
    values = []
    for yy in (y0, y1):
        scan = []
        for xx in (x0, x1):
            s = 2 * xx / 31 - 1
            sample = evaluate(H * (yy / 31) ** 2, s * abs(s), count=32, steps=24, lut=lut)
            scan.append(np.array(sample['response']))
        values.append(scan[0] * (1 - (x - x0)) + scan[1] * (x - x0))
    response = values[0] * (1 - (y - y0)) + values[1] * (y - y0)
    current['lut_response'] = response.tolist()
    current['lut_relative_error'] = (response / reference - 1).tolist()
    return current


def build_reference(output_dir):
    started = time.perf_counter()
    lut = make_transmittance_lut()
    result = {'parameters': {'radius': R, 'height': H, 'rayleigh': RAY.tolist(), 'rayleighHeight': HR,
                             'mieScattering': MS, 'mieAbsorption': MA, 'mieHeight': HM, 'groundAlbedo': 0}, 'anchors': []}
    for height in [0.0, 1500.0, 8000.0]:
        for mu in [1.0, .5, 0.0]:
            item = {'height': height, 'sunZenithCosine': mu}
            item['reference'] = evaluate(height, mu)
            item['current'] = compare_current(height, mu, item['reference']['response'], lut)
            result['anchors'].append(item)
            print(json.dumps(item), flush=True)
    result['convergence'] = {}
    for height, mu in [(0.0, 0.0), (1500.0, .5), (8000.0, 0.0)]:
        result['convergence'][f'{height},{mu}'] = evaluate(height, mu, count=2048, steps=256, sun_steps=256)
    result['thin_density'] = {}
    for density in [1.0, .1, .01, .001, 0.0, 10.0, 100.0]:
        result['thin_density'][str(density)] = evaluate(1500, .5, density=density)
    result['elapsed_seconds'] = time.perf_counter() - started
    output_path = output_dir / REFERENCE_FILE
    output_path.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(f'Reference written to {output_path} in {result["elapsed_seconds"]:.3f} seconds', flush=True)
    return 0


def analyze_current(output_dir):
    reference_path = output_dir / REFERENCE_FILE
    if not reference_path.is_file():
        print(f'Error: reference input is missing: {reference_path}. Run without --low to generate it.', file=sys.stderr)
        return 1
    lut = make_transmittance_lut()
    rows = []
    for anchor in json.loads(reference_path.read_text(encoding='utf-8'))['anchors']:
        row = {key: anchor[key] for key in ('height', 'sunZenithCosine', 'reference')}
        row['current'] = compare_current(row['height'], row['sunZenithCosine'], row['reference']['response'], lut)
        rows.append(row)
        print(row['height'], row['sunZenithCosine'], row['current']['lut_relative_error'], flush=True)
    output_path = output_dir / COMPARISON_FILE
    output_path.write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
    max_error = max(abs(error) for row in rows for error in row['current']['lut_relative_error'])
    print(f'Maximum signed-square LUT relative error at the reference anchors: {max_error:.12%}', flush=True)
    print(f'Comparison written to {output_path}', flush=True)
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output-dir', type=Path, default=DEFAULT_OUTPUT_DIR,
                        help=f'directory for reference and comparison JSON files (default: {DEFAULT_OUTPUT_DIR})')
    parser.add_argument('--low', action='store_true',
                        help='compare the current 32-direction/24-step LUT against reference JSON in --output-dir')
    args = parser.parse_args()
    output_dir = args.output_dir.resolve()
    if output_dir.exists() and not output_dir.is_dir():
        print(f'Error: output directory is not a directory: {output_dir}', file=sys.stderr)
        return 1
    if args.low:
        return analyze_current(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)
    return build_reference(output_dir)


if __name__ == '__main__':
    sys.exit(main())
