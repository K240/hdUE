"""Generate the UsdPreviewSurface regression scene.

Five cards, left to right, are lit by one RectLight in front of a dark wall:
  Translucent    opacity 0.5, must receive the RectLight
  Textured       texture with scale 0.5; no constant color may tint it
  Emissive       constant green emission
  EmissiveImage  textured emission
  Reversed       back faces only: DoubleSided is visible, SingleSided is not
"""
from pathlib import Path
import sys
from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade


def main(output):
    stage = Usd.Stage.CreateNew(str(output))
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1)
    stage.SetDefaultPrim(UsdGeom.Xform.Define(stage, "/World").GetPrim())

    def material(name, texture=None, emissive_texture=None, scale=None, **inputs):
        result = UsdShade.Material.Define(stage, "/World/Looks/" + name)
        root = result.GetPath()
        shader = UsdShade.Shader.Define(stage, root.AppendChild("Surface"))
        shader.CreateIdAttr("UsdPreviewSurface")
        for key, value in inputs.items():
            kind = Sdf.ValueTypeNames.Color3f if isinstance(value, tuple) else Sdf.ValueTypeNames.Float
            shader.CreateInput(key, kind).Set(Gf.Vec3f(*value) if isinstance(value, tuple) else value)
        reader = None
        for key, file in (("diffuseColor", texture), ("emissiveColor", emissive_texture)):
            if not file:
                continue
            if not reader:
                reader = UsdShade.Shader.Define(stage, root.AppendChild("UV"))
                reader.CreateIdAttr("UsdPrimvarReader_float2")
                reader.CreateInput("varname", Sdf.ValueTypeNames.String).Set("st")
                reader.CreateOutput("result", Sdf.ValueTypeNames.Float2)
            image = UsdShade.Shader.Define(stage, root.AppendChild(key))
            image.CreateIdAttr("UsdUVTexture")
            image.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(Sdf.AssetPath(file))
            image.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(reader.ConnectableAPI(), "result")
            if scale:
                image.CreateInput("scale", Sdf.ValueTypeNames.Float4).Set(Gf.Vec4f(scale, scale, scale, 1))
            image.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
            shader.CreateInput(key, Sdf.ValueTypeNames.Color3f).ConnectToSource(image.ConnectableAPI(), "rgb")
        result.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), "surface")
        return result

    def card(name, x, look, y=0.0, z=0.0, width=0.8, height=0.8, reverse=False, double_sided=None):
        mesh = UsdGeom.Mesh.Define(stage, "/World/" + name)
        w, h = width / 2, height / 2
        mesh.CreatePointsAttr([(x - w, y - h, z), (x + w, y - h, z), (x + w, y + h, z), (x - w, y + h, z)])
        mesh.CreateFaceVertexCountsAttr([4])
        mesh.CreateFaceVertexIndicesAttr([3, 2, 1, 0] if reverse else [0, 1, 2, 3])
        mesh.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
        if double_sided is not None:
            mesh.CreateDoubleSidedAttr(double_sided)
        st = UsdGeom.PrimvarsAPI(mesh).CreatePrimvar("st", Sdf.ValueTypeNames.TexCoord2fArray, UsdGeom.Tokens.vertex)
        st.Set([(0, 0), (1, 0), (1, 1), (0, 1)])
        UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(look)

    checker = "../substrate/textures/color.png"
    white = material("White", diffuseColor=(0.6, 0.6, 0.6), roughness=0.8)
    card("Wall", 0, material("Wall", diffuseColor=(0.02, 0.02, 0.02), roughness=1.0), z=-1, width=12, height=6)
    card("Translucent", -2, material("Translucent", diffuseColor=(0.8, 0.8, 0.8), roughness=0.5, opacity=0.5))
    card("Textured", -1, material("Textured", checker, scale=0.5, diffuseColor=(1.0, 0.0, 0.0), roughness=0.8))
    card("Emissive", 0, material("Emissive", diffuseColor=(0.0, 0.0, 0.0), emissiveColor=(0.0, 0.5, 0.0), roughness=1.0))
    card("EmissiveImage", 1, material("EmissiveImage", emissive_texture=checker, diffuseColor=(0.0, 0.0, 0.0), roughness=1.0))
    card("DoubleSided", 2, white, y=0.25, height=0.4, reverse=True, double_sided=True)
    card("SingleSided", 2, white, y=-0.25, height=0.4, reverse=True)

    light = UsdLux.RectLight.Define(stage, "/World/RectLight")
    light.CreateWidthAttr(4); light.CreateHeightAttr(1); light.CreateIntensityAttr(3)
    UsdGeom.XformCommonAPI(light).SetTranslate((0, 1.5, 3))
    UsdGeom.XformCommonAPI(light).SetRotate((-25, 0, 0))
    camera = UsdGeom.Camera.Define(stage, "/Camera")
    camera.CreateHorizontalApertureAttr(36); camera.CreateVerticalApertureAttr(12)
    camera.CreateFocalLengthAttr(36); camera.CreateClippingRangeAttr(Gf.Vec2f(0.1, 100))
    UsdGeom.XformCommonAPI(camera).SetTranslate((0, 0, 5))
    stage.GetRootLayer().Save()


if __name__ == "__main__":
    main(Path(sys.argv[1]))
