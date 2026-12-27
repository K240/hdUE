"""Check rendered cards of samples/preview_surface/preview_surface.usda.

Render the sample at 960x320 with Test-Hydra.ps1 -Mode both -Cycles 1, then pass
its output directory. Both render modes must satisfy the same expectations.
"""
from array import array
from pathlib import Path
import sys

CARDS = dict(translucent=(-2, 0), textured=(-1, 0), emissive=(0, 0), image=(1, 0), double=(2, .25), single=(2, -.25))


def patch(path, x, y, radius=12):
    with path.open("rb") as file:
        if file.readline().strip() != b"PF":
            raise AssertionError(f"Expected RGB PFM: {path}")
        width, height = map(int, file.readline().split())
        if float(file.readline()) >= 0:
            raise AssertionError("Expected little-endian PFM")
        pixels = array("f", file.read())
    # Cards sit 5 units from a camera with a 5-unit horizontal view.
    column, row = int(width / 2 + x * width / 5), int(height / 2 + y * width / 5)
    total = [0.0] * 3
    for r in range(row - radius, row + radius):
        for c in range(column - radius, column + radius):
            for i in range(3):
                total[i] += pixels[(r * width + c) * 3 + i]
    return [value / (4 * radius * radius) for value in total]


def check(condition, message, values):
    if not condition:
        raise AssertionError(f"{message}: {values}")


def main(directory):
    results = {}
    for mode in ("realtime", "pathtraced"):
        v = results[mode] = {name: patch(directory / f"cycle-0-{mode}.pfm", *at) for name, at in CARDS.items()}
        check(min(v["translucent"]) > .05, mode + " translucent card misses the RectLight", v)
        check(abs(v["emissive"][1] - .5) < .03 and v["emissive"][0] < .03, mode + " constant emission", v)
        check(max(v["image"]) > .1, mode + " textured emission", v)
        check(min(v["double"]) > .1 and max(v["single"]) < .02, mode + " sidedness", v)
        # Both cards show the same texels; the diffuse one keeps their hue.
        for a, b in ((0, 1), (0, 2)):
            expected, actual = v["image"][b] / v["image"][a], v["textured"][b] / v["textured"][a]
            check(abs(expected - actual) < .1, mode + " diffuse texture is tinted", v)
    a, b = results["realtime"]["translucent"], results["pathtraced"]["translucent"]
    check(all(abs(x - y) < .15 * y for x, y in zip(a, b)), "Translucent lighting differs between render modes", (a, b))
    print("PASS preview surface lighting, textures, emission and sidedness")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
