"""UsdPreviewSurface inputs: every card must look like its plain twin.

    python tests/preview_maps_render.py make DIRECTORY
    hdue_usd_render ... --input DIRECTORY/maps.usda --width 1200 --height 600 --output OUT
    python tests/preview_maps_render.py check OUT [--materialx]

Add --materialx for an image from a host that also reads the MaterialX outputs,
such as Houdini.
"""
from array import array
from math import cos, radians, sin, sqrt
from pathlib import Path
import struct
import sys
import zlib

COLUMNS, ROWS, SIZE = 12, 6, .9


def png(path, rows, depth=8):
    height, width, channels = len(rows), len(rows[0]), len(rows[0][0])
    raw = b"".join(b"\0" + b"".join(struct.pack(">" + ("B" if depth == 8 else "H") * channels, *p) for p in row) for row in rows)
    chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, depth, {1: 0, 3: 2, 4: 6}[channels], 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def solid(*color):
    return [[color] * 8 for _ in range(8)]


def shader(inputs, nodes=""):
    lines = "\n".join("                " + line for line in ["int inputs:useSpecularWorkflow = 0"][:0] + inputs)
    return f'''            token outputs:surface.connect = <{{path}}/S.outputs:surface>
            def Shader "S"
            {{{{
                uniform token info:id = "UsdPreviewSurface"
{lines}
                token outputs:surface
            }}}}
{nodes}'''


def texture(name, file, extra="", space="raw", uv="R"):
    return f'''            def Shader "{name}"
            {{{{
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @{file}@
                token inputs:sourceColorSpace = "{space}"
                float2 inputs:st.connect = <{{path}}/{uv}.outputs:result>
                {extra}
                float outputs:r
                float outputs:g
                float outputs:b
                float outputs:a
                float3 outputs:rgb
            }}}}
'''


def reader(name="R", varname="st", kind="float2"):
    return f'''            def Shader "{name}"
            {{{{
                uniform token info:id = "UsdPrimvarReader_{kind}"
                string inputs:varname = "{varname}"
                {kind.replace("float3", "float3")} outputs:result
            }}}}
'''


ROUGH = "float inputs:roughness = 1"
GREY = "color3f inputs:diffuseColor = (0.5, 0.5, 0.5)"
TILT = (.4, .3, sqrt(1 - .25))
SCALE, ANGLE, MOVE = (1.5, .5), 30, (.2, .1)
FULL = [(0, 0), (1, 0), (1, 1), (0, 1)]


def moved(uv):
    x, y = uv[0] * SCALE[0], uv[1] * SCALE[1]
    c, s = cos(radians(ANGLE)), sin(radians(ANGLE))
    return x * c - y * s + MOVE[0], x * s + y * c + MOVE[1]


def color(file, extra="", space="raw", uv="R", nodes=None):
    return shader(["color3f inputs:diffuseColor.connect = <{path}/T.outputs:rgb>", ROUGH], texture("T", file, extra, space, uv) + (reader() if nodes is None else nodes))


# name: (card, twin). A card is (material body or None, options).
PAIRS = {
    "raw color": ((color("half.png"), {}), (shader([GREY, ROUGH]), {})),
    "sRGB color": ((color("srgb.png", space="sRGB"), {}), (shader([GREY, ROUGH]), {})),
    "automatic color": ((color("srgb.png", space="auto"), {}), (shader([GREY, ROUGH]), {})),
    "sixteen bits": ((color("half16.png", space="auto"), {}), (shader([GREY, ROUGH]), {})),
    "scale and bias": ((color("half.png", "float4 inputs:scale = (0.4, 0.4, 0.4, 1)\n                float4 inputs:bias = (0.1, 0.1, 0.1, 0)"), {}),
                       (shader(["color3f inputs:diffuseColor = (0.3, 0.3, 0.3)", ROUGH]), {})),
    "roughness and metallic channels": (
        (shader([GREY, "float inputs:roughness.connect = <{path}/T.outputs:g>", "float inputs:metallic.connect = <{path}/T.outputs:b>"], texture("T", "orm.png") + reader()), {}),
        (shader([GREY, "float inputs:roughness = 0.4", "float inputs:metallic = 0.8"]), {})),
    "flat normal": ((shader([GREY, ROUGH, "normal3f inputs:normal.connect = <{path}/T.outputs:rgb>"],
                            texture("T", "flat.png", "float4 inputs:scale = (2, 2, 2, 1)\n                float4 inputs:bias = (-1, -1, -1, 0)") + reader()), {}), (shader([GREY, ROUGH]), {})),
    "tilted normal": ((shader([GREY, ROUGH, "normal3f inputs:normal.connect = <{path}/T.outputs:rgb>"],
                              texture("T", "tilt.png", "float4 inputs:scale = (2, 2, 2, 1)\n                float4 inputs:bias = (-1, -1, -1, 0)") + reader()), {}),
                      (shader([GREY, ROUGH]), {"normal": TILT})),
    "UV transform": ((color("quad.png", uv="X", nodes=reader() + f'''            def Shader "X"
            {{{{
                uniform token info:id = "UsdTransform2d"
                float2 inputs:in.connect = <{{path}}/R.outputs:result>
                float inputs:rotation = {ANGLE}
                float2 inputs:scale = {SCALE}
                float2 inputs:translation = {MOVE}
                float2 outputs:result
            }}}}
'''), {}), (color("quad.png"), {"uv": [moved(p) for p in FULL]})),
    "clamped wrap": ((color("quad.png", 'token inputs:wrapS = "clamp"\n                token inputs:wrapT = "clamp"'), {"uv": [(1.2, 1.2), (3, 1.2), (3, 3), (1.2, 3)]}),
                     (color("quad.png"), {"uv": [(.7, .7), (.8, .7), (.8, .8), (.7, .8)]})),
    "named UV set": ((color("quad.png", nodes=reader(varname="map1")), {"uvname": "map1"}), (color("quad.png"), {})),
    "opacity threshold": ((shader([GREY, ROUGH, "float inputs:opacity.connect = <{path}/T.outputs:r>", "float inputs:opacityThreshold = 0.5"], texture("T", "mask.png") + reader()), {}),
                          (shader([GREY, ROUGH]), {"left": True})),
    "opacity image": ((shader([GREY, ROUGH, "float inputs:opacity.connect = <{path}/T.outputs:r>"], texture("T", "half.png") + reader()), {}),
                      (shader([GREY, ROUGH, "float inputs:opacity = 0.50196"]), {})),
    "specular color": ((shader([GREY, "float inputs:roughness = 0.4", "int inputs:useSpecularWorkflow = 1", "color3f inputs:specularColor = (0.04, 0.04, 0.04)"]), {}),
                       (shader([GREY, "float inputs:roughness = 0.4"]), {})),
    "emissive scale": ((shader(["color3f inputs:diffuseColor = (0, 0, 0)", ROUGH, "color3f inputs:emissiveColor.connect = <{path}/T.outputs:rgb>"],
                               texture("T", "half.png", "float4 inputs:bias = (0.2, 0.2, 0.2, 0)") + reader()), {}),
                       (shader(["color3f inputs:diffuseColor = (0, 0, 0)", ROUGH, "color3f inputs:emissiveColor = (0.702, 0.702, 0.702)"]), {})),
    "display color": ((None, {"colors": [(.8, .1, .1), (.1, .1, .8)]}), (color("sides.png"), {"rough": .5})),
    "color primvar": ((shader(["color3f inputs:diffuseColor.connect = <{path}/C.outputs:result>", ROUGH], reader("C", "tint", "float3")), {"colors": [(.8, .1, .1), (.1, .1, .8)], "colorname": "tint"}),
                      (color("sides.png"), {})),
    "MaterialX surface": (('''            token outputs:mtlx:surface.connect = <{path}/S.outputs:surface>
            def Shader "S"
            {{
                uniform token info:id = "ND_standard_surface_surfaceshader"
                float inputs:base = 1
                color3f inputs:base_color = (0.5, 0.5, 0.5)
                float inputs:specular_roughness = 1
                token outputs:surface
            }}
''', {}), (shader([GREY, ROUGH]), {})),
    "MaterialX network": (('''            token outputs:mtlx:surface.connect = <{path}/S.outputs:surface>
            def Shader "S"
            {{
                uniform token info:id = "ND_standard_surface_surfaceshader"
                color3f inputs:base_color.connect = <{path}/M.outputs:out>
                float inputs:base = 1
                float inputs:specular_roughness = 1
                token outputs:surface
            }}
            def Shader "M"
            {{
                uniform token info:id = "ND_multiply_color3"
                color3f inputs:in1.connect = <{path}/I.outputs:out>
                color3f inputs:in2.connect = <{path}/X.outputs:out>
                color3f outputs:out
            }}
            def Shader "X"
            {{
                uniform token info:id = "ND_mix_color3"
                color3f inputs:bg = (1, 1, 1)
                color3f inputs:fg = (0, 0, 0)
                float inputs:mix = 0.4
                color3f outputs:out
            }}
            def Shader "I"
            {{
                uniform token info:id = "ND_image_color3"
                asset inputs:file = @quad.png@ (colorSpace = "raw")
                color3f outputs:out
            }}
''', {}), (color("quad.png", "float4 inputs:scale = (0.6, 0.6, 0.6, 1)"), {})),
    "preview before MaterialX": ((shader([GREY, ROUGH]) + '''            token outputs:mtlx:surface.connect = <{path}/P.outputs:surface>
            def Shader "P"
            {{
                uniform token info:id = "ND_standard_surface_surfaceshader"
                color3f inputs:base_color = (0.9, 0.1, 0.1)
                token outputs:surface
            }}
''', {}), (shader([GREY, ROUGH]), {})),
}


def place(index):
    return (index % COLUMNS - (COLUMNS - 1) / 2), ((ROWS - 1) / 2 - index // COLUMNS)


def card(index, body, options):
    x, y = place(index); h = SIZE / 2
    name = f"Card{index}"
    right = x if options.get("left") else x + h
    points = [(x - h, y - h, 0), (right, y - h, 0), (right, y + h, 0), (x - h, y + h, 0)]
    counts, faces = "[4]", "[0, 1, 2, 3]"
    uv = options.get("uv", FULL)
    if options.get("left"):
        uv = [(0, 0), (.5, 0), (.5, 1), (0, 1)]
    extra = ""
    if "colors" in options:
        points += [(x, y - h, 0), (x, y + h, 0)]; uv = uv + [(.5, 0), (.5, 1)]
        counts, faces = "[4, 4]", "[0, 4, 5, 3, 4, 1, 2, 5]"
        extra = f'''        color3f[] primvars:{options.get("colorname", "displayColor")} = {options["colors"]} (interpolation = "uniform")\n'''
    material = "" if body is None else f'''        def Material "Look"
        {{
{body.format(path=f"/World/{name}/Look")}        }}
'''
    binding = "" if body is None else f"        rel material:binding = </World/{name}/Look>\n"
    return f'''    def Mesh "{name}" (prepend apiSchemas = ["MaterialBindingAPI"])
    {{
        int[] faceVertexCounts = {counts}
        int[] faceVertexIndices = {faces}
        point3f[] points = {points}
        normal3f[] normals = {[options.get("normal", (0, 0, 1))] * len(points)} (interpolation = "vertex")
        texCoord2f[] primvars:{options.get("uvname", "st")} = {uv} (interpolation = "vertex")
        uniform token subdivisionScheme = "none"
{extra}{binding}{material}    }}
'''


def make(directory):
    directory.mkdir(parents=True, exist_ok=True)
    png(directory / "half.png", solid(128, 128, 128)); png(directory / "srgb.png", solid(188, 188, 188))
    png(directory / "half16.png", solid(32768, 32768, 32768), 16); png(directory / "orm.png", solid(230, 102, 204))
    png(directory / "flat.png", solid(128, 128, 255)); png(directory / "tilt.png", solid(*[round((v + 1) * 127.5) for v in TILT]))
    corner = {(0, 0): (255, 40, 40), (1, 0): (40, 255, 40), (0, 1): (40, 40, 255), (1, 1): (230, 230, 40)}
    png(directory / "quad.png", [[corner[c // 32, r // 32] for c in range(64)] for r in range(64)])
    png(directory / "mask.png", [[(255 if c < 32 else 0,) * 3 for c in range(64)] for _ in range(64)])
    png(directory / "sides.png", [[(204, 26, 26) if c < 32 else (26, 26, 204) for c in range(64)] for _ in range(64)])
    cards = "".join(card(i * 2 + side, *pair[side]) for i, pair in enumerate(PAIRS.values()) for side in (0, 1))
    (directory / "maps.usda").write_text(f'''#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)
def Camera "Camera"
{{
    float focalLength = 200
    float horizontalAperture = 20
    float verticalAperture = 10
    float2 clippingRange = (1, 1000)
    double3 xformOp:translate = (0, 0, 120)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}}
def Xform "World"
{{
    def DistantLight "Light"
    {{
        float inputs:intensity = 3
        float inputs:angle = 0.53
        float3 xformOp:rotateXYZ = (-25, 20, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
    }}
{cards}}}
''')


def check(directory, materialx=False):
    failed = []
    for mode in ("realtime", "pathtraced"):
        path = directory / f"cycle-0-{mode}.pfm"
        if not path.exists():
            continue
        with path.open("rb") as file:
            assert file.readline().strip() == b"PF"
            width, height = map(int, file.readline().split()); assert float(file.readline()) < 0
            pixels = array("f", file.read())
        unit = width / COLUMNS

        def quarter(index, u, v):
            x, y = place(index)
            column, row, r = int(width / 2 + (x + (u - .5) * SIZE) * unit), int(height / 2 + (y + (v - .5) * SIZE) * unit), 6
            return [sum(pixels[(j * width + i) * 3 + c] for j in range(row - r, row + r) for i in range(column - r, column + r)) / (4 * r * r) for c in range(3)]
        for i, name in enumerate(PAIRS):
            # The standalone host hands over universal outputs only.
            if name.startswith("MaterialX") and not materialx:
                continue
            worst, values = 0, None
            for u, v in ((.2, .2), (.8, .2), (.2, .8), (.8, .8)):
                a, b = quarter(i * 2, u, v), quarter(i * 2 + 1, u, v)
                error = max(abs(p - q) for p, q in zip(a, b)) / max(.05, *b)
                if error >= worst:
                    worst, values = error, ([round(p, 3) for p in a], [round(q, 3) for q in b])
            ok = worst < .06
            print(f"{'ok  ' if ok else 'FAIL'} {mode:10} {name:32} {worst:.3f} {values}")
            if not ok:
                failed.append((mode, name))
    assert not failed, failed
    print("PASS preview surface maps")


if __name__ == "__main__":
    {"make": make, "check": check}[sys.argv[1]](Path(sys.argv[2]), *(["materialx"] if "--materialx" in sys.argv else []))
