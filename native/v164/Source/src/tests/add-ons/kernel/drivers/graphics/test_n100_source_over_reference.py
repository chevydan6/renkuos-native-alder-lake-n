#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Independent RGB source-over oracle and controls for a host RM004 PPM.

Usage: test_n100_source_over_reference.py REFERENCE_PPM [--report JSON]
No rendering, target access, or changes to the supplied reference.
"""
import argparse
import hashlib
import json
import math
from pathlib import Path
from PIL import Image


def composite(source, destination):
    alpha = min(max(source[3], 0.0), 1.0)
    return tuple(min(max(source[i], 0.0), 1.0) * alpha
                 + min(max(destination[i], 0.0), 1.0) * (1.0 - alpha)
                 for i in range(3)) + (alpha + destination[3] * (1.0 - alpha),)


def oracle(x, y, width, height):
    nx, ny = 2 * (x + .5) / width - 1, 2 * (y + .5) / height - 1
    red = (.74 - ny) / 1.52
    blue = ((1 - red) + nx / .79) / 2
    green = 1 - red - blue
    if min(red, green, blue) < 0:
        return (10, 15, 23), False, True
    # The base triangle is stored in the UNORM attachment before overlay.
    base = tuple(round(255 * v) for v in (red, green, blue))
    # Overlay vertices (-.25,-.25),(.25,-.25),(0,.25).
    top = (ny + .25) / .5
    right = (1 - top + nx / .25) / 2
    left = 1 - top - right
    inside = min(top, right, left) >= 0
    stable = min(red, green, blue) > .02 and (
        min(top, right, left) > .02 if inside else
        max(-top, -right, -left) > .02)
    if inside:
        rgba = composite((1, 1, 0, .5), tuple(v / 255 for v in base) + (1,))
        return tuple(round(255 * c) for c in rgba[:3]), True, stable
    return base, False, stable


def check(image):
    width, height = image.size
    assert (width, height) == (512, 384), 'require source offscreen512x384'
    counts = {'overlay': 0, 'base_or_clear': 0}
    mismatches = []
    for y in range(4, height, 4):
        for x in range(4, width, 4):
            expected, overlay, stable = oracle(x, y, width, height)
            if not stable:
                continue
            counts['overlay' if overlay else 'base_or_clear'] += 1
            actual = image.getpixel((x, y))
            if max(abs(a - b) for a, b in zip(actual, expected)) > 2:
                mismatches.append({'coordinate': [x, y], 'actual': actual,
                                   'expected': expected})
    return dict(passed=not mismatches and counts['overlay'] > 100,
                samples=counts, mismatch_count=len(mismatches),
                first_mismatches=mismatches[:8])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reference', type=Path)
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    before = hashlib.sha256(args.reference.read_bytes()).hexdigest()
    image = Image.open(args.reference).convert('RGB')
    positive = check(image)
    assert positive['passed'], positive
    wrong = image.copy()
    for y in range(image.height):
        for x in range(image.width):
            _, overlay, stable = oracle(x, y, image.width, image.height)
            if overlay and stable:
                wrong.putpixel((x, y), (255, 255, 0))
    negative = check(wrong)
    assert not negative['passed'], 'opaque replacement must fail'
    # Alpha ONE differs from RGB SRC_ALPHA. PPM drops alpha, so this is an
    # equation control, not a measured native alpha-channel assertion.
    result = composite((1, 1, 0, .5), (.2, .4, .8, 1))
    assert all(abs(a - b) < 1e-12 for a, b in zip(result, (.6, .7, .4, 1)))
    wrong_alpha = .5 * .5 + 1 * (1 - .5)
    assert wrong_alpha == .75 and wrong_alpha != result[3]
    assert composite((1, 0, 0, 0), (.2, .4, .8, 1)) == (.2, .4, .8, 1)
    assert composite((1, 0, 0, 1), (.2, .4, .8, 1)) == (1, 0, 0, 1)
    assert hashlib.sha256(args.reference.read_bytes()).hexdigest() == before
    report = dict(status='PASS', reference=str(args.reference), sha256=before,
                  positive=positive, opaque_replacement_negative=negative,
                  rgba_equation=list(result), incorrect_alpha_factor_result=wrong_alpha,
                  scope='Host reference RGB and equation controls only; no native blend or GPU execution claim')
    if args.report:
        args.report.write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
