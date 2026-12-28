"""The outside of a hollow bottle must keep its reflections in Lumen.

A bottle has four translucent layers along a ray. Without per-pixel sorting
(r.OIT.SortedPixels) the inner walls are drawn over the highlight.

python tests/glass_layers.py scene out/glass
hdue_usd_render ... --input out/glass/glass.usda --renderer-settings out/glass/settings.json --mode both --width 480 --height 480 --time 0 --output out/glass/render
python tests/glass_layers.py check out/glass/render

F90 dims the outline of the walls and keeps the highlight. Render again with
out/glass/settings_f90.json, --mode realtime and --output out/glass/f90, then
python tests/glass_layers.py edge out/glass
"""
import json
import math
import struct
import sys
from pathlib import Path


def sky(path):
    """A dark latlong with one bright window, as Radiance HDR without RLE."""
    width, height = 256, 128
    dark, bright = bytes((82, 82, 82, 123)), bytes((192, 192, 192, 131))   # .01 and 6
    rows = []
    for y in range(height):
        v = (y + .5) / height * 180
        rows.append(b"".join(bright if 30 < v < 75 and 60 < (x + .5) / width * 360 < 120 else dark for x in range(width)))
    path.write_bytes(f"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y {height} +X {width}\n".encode() + b"".join(rows))


def bottle(sides=48):
    outside = [(0, 0), (3.5, 0), (3.6, 11), (3.2, 12.6), (1.5, 15), (1.3, 19)]
    inside = [(1.0, 19), (1.2, 15.1), (2.9, 12.4), (3.3, 10.9), (3.2, .5), (0, .5)]
    profile = outside + inside
    points = [(r * math.cos(2 * math.pi * s / sides), y, r * math.sin(2 * math.pi * s / sides)) for r, y in profile for s in range(sides)]
    faces = [(i * sides + s, (i + 1) * sides + s, (i + 1) * sides + (s + 1) % sides, i * sides + (s + 1) % sides)
             for i in range(len(profile) - 1) for s in range(sides)]
    return points, faces


def scene(folder):
    folder.mkdir(parents=True, exist_ok=True)
    sky(folder / "sky.hdr")
    points, faces = bottle()
    text = lambda items: ", ".join("(%.5f, %.5f, %.5f)" % p for p in items)
    (folder / "glass.usda").write_text(f'''#usda 1.0
(
    metersPerUnit = 0.01
    upAxis = "Y"
)
def Material "Glass" {{
    token outputs:surface.connect = </Glass/Preview.outputs:surface>
    def Shader "Preview" {{
        uniform token info:id = "UsdPreviewSurface"
        float inputs:opacity = 0.5
        token outputs:surface
    }}
}}
def Mesh "Bottle" (prepend apiSchemas = ["MaterialBindingAPI"]) {{
    uniform bool doubleSided = 1
    uniform token subdivisionScheme = "none"
    int[] faceVertexCounts = [{", ".join("4" for _ in faces)}]
    int[] faceVertexIndices = [{", ".join(str(i) for f in faces for i in f)}]
    point3f[] points = [{text(points)}]
    rel material:binding = </Glass>
}}
def Mesh "Floor" {{
    uniform token subdivisionScheme = "none"
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(-300, -0.1, -300), (-300, -0.1, 300), (300, -0.1, 300), (300, -0.1, -300)]
    color3f[] primvars:displayColor = [(0.02, 0.02, 0.02)]
}}
def Camera "Camera" {{
    float focalLength = 60
    float horizontalAperture = 24
    float verticalAperture = 24
    float2 clippingRange = (1, 10000)
    matrix4d xformOp:transform = ((1, 0, 0, 0), (0, 0.97014, -0.24254, 0), (0, 0.24254, 0.97014, 0), (0, 24.5, 60, 1))
    uniform token[] xformOpOrder = ["xformOp:transform"]
}}
def DomeLight "Sky" {{
    asset inputs:texture:file = @./sky.hdr@
    token inputs:texture:format = "latlong"
}}
''')
    glass = dict(IOR=1.508, Roughness=.126, AttenuationColor=[.53, .19, .06], AttenuationDistanceCm=.06, SurfaceThicknessCm=.3, Coverage=1.0)
    for name, extra in (("settings", {}), ("settings_f90", dict(F90=.2))):
        (folder / f"{name}.json").write_text(json.dumps(dict(version=1, settings=dict(
            nativeMaterialAssets={"/Glass": "/Game/HdUE/M_Glass.M_Glass"}, nativeMaterialParameters={"/Glass": {**glass, **extra}})), indent=1))


def load(path):
    data = path.read_bytes().split(b"\n", 3)
    width, height = map(int, data[1].split())
    values = struct.unpack(f"<{width * height * 3}f", data[3])
    return width, height, [.2126 * values[i] + .7152 * values[i + 1] + .0722 * values[i + 2] for i in range(0, len(values), 3)]


def check(folder):
    marks = []
    for mode in ("realtime", "pathtraced"):
        width, height, light = load(folder / f"cycle-0-{mode}.pfm")
        # The bottle's columns, above its foot, where light also passes through.
        marks.append({(x, y) for y in range(height // 4, height) for x in range(int(width * .36), int(width * .64)) if light[y * width + x] > .04})
    realtime, traced = marks
    overlap = len(realtime & traced) / max(1, len(realtime | traced))
    print(f"highlight pixels realtime {len(realtime)}, pathtraced {len(traced)}, overlap {overlap:.2f}")
    assert len(traced) > 100, "the fixture shows no highlight"
    assert overlap > .6, "the highlight of the outer wall is hidden or misplaced"
    print("PASS glass layers")


def edge(folder):
    width, height, physical = load(folder / "render" / "cycle-0-realtime.pfm")
    _, _, subdued = load(folder / "f90" / "cycle-0-realtime.pfm")
    peaks = [sorted(light)[-len(light) // 1000] for light in (physical, subdued)]
    dimmed = sum(a - b > .002 and a > 1.3 * b for a, b in zip(physical, subdued))
    brightened = sum(b - a > .002 and b > 1.3 * a for a, b in zip(physical, subdued))
    print(f"highlight {peaks[0]:.3f} -> {peaks[1]:.3f}, pixels dimmed {dimmed}, brightened {brightened}")
    assert peaks[1] > .9 * peaks[0], "F90 dims the highlight that faces the camera"
    assert dimmed > 500 and brightened < dimmed / 50, "F90 does not subdue the edges"
    print("PASS glass edges")


if __name__ == "__main__":
    dict(scene=scene, check=check, edge=edge)[sys.argv[1]](Path(sys.argv[2]))
