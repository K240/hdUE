"""One light a frame over a gray floor, for comparing renderers in numbers.

    python tests/light_match.py make FILE.usda
    husk -R BRAY_HdKarma -f 1 -n 12 -r 160 90 -c /Camera -o karma.$F.exr FILE.usda
    hdue_usd_render FILE.usda /Camera ... --time N        (once a frame)
"""
import sys
from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade

stage = Usd.Stage.CreateNew(sys.argv[2])
UsdGeom.SetStageUpAxis(stage, "Y"); UsdGeom.SetStageMetersPerUnit(stage, 1)
camera = UsdGeom.Camera.Define(stage, "/Camera")
camera.CreateFocalLengthAttr(35); camera.CreateHorizontalApertureAttr(24); camera.CreateVerticalApertureAttr(13.5)
camera.CreateClippingRangeAttr(Gf.Vec2f(.1, 1000)); camera.AddTranslateOp().Set(Gf.Vec3d(0, 4, 0)); camera.AddRotateXOp().Set(-90)
material = UsdShade.Material.Define(stage, "/Gray"); shader = UsdShade.Shader.Define(stage, "/Gray/S"); shader.CreateIdAttr("UsdPreviewSurface")
shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(.5)); shader.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(1)
shader.CreateInput("useSpecularWorkflow", Sdf.ValueTypeNames.Int).Set(1); shader.CreateInput("specularColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(0))
material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), "surface")
floor = UsdGeom.Mesh.Define(stage, "/Floor"); floor.CreatePointsAttr([(-3, 0, 3), (3, 0, 3), (3, 0, -3), (-3, 0, -3)])
floor.CreateFaceVertexCountsAttr([4]); floor.CreateFaceVertexIndicesAttr([0, 1, 2, 3]); floor.CreateSubdivisionSchemeAttr("none")
UsdShade.MaterialBindingAPI.Apply(floor.GetPrim()).Bind(material)

frame = 0
def light(kind, intensity, normalize, **values):
    global frame
    frame += 1
    prim = kind.Define(stage, f"/L{frame}"); prim.CreateIntensityAttr(intensity); prim.CreateNormalizeAttr(normalize)
    for name, value in values.items():
        if name != "scale": prim.GetPrim().GetAttribute("inputs:" + name).Set(value)
    if kind is not UsdLux.DomeLight:
        prim.AddTranslateOp().Set(Gf.Vec3d(0, 6, 0)); prim.AddRotateXOp().Set(-90)
        if "scale" in values: prim.AddScaleOp().Set(Gf.Vec3f(values["scale"]))
    visible = prim.CreateVisibilityAttr()
    for f in range(1, 13): visible.Set("inherited" if f == frame else "invisible", f)

white = Gf.Vec3f(1)
light(UsdLux.DistantLight, 3, True, angle=.53)
light(UsdLux.DistantLight, 5000, False, angle=1.38)
light(UsdLux.DistantLight, 50, False, angle=10.)
light(UsdLux.DistantLight, 3, False, angle=0.)
light(UsdLux.RectLight, 20, False, width=2., height=1.)
light(UsdLux.RectLight, 20, True, width=2., height=1.)
light(UsdLux.SphereLight, 20, False, radius=.5)
light(UsdLux.SphereLight, 20, True, radius=.5)
light(UsdLux.DiskLight, 20, False, radius=.5)
light(UsdLux.CylinderLight, 20, False, radius=.2, length=2.)
light(UsdLux.DomeLight, 1, False)
light(UsdLux.RectLight, 20, False, width=2., height=1., scale=1.5, color=Gf.Vec3f(4, 2, 1))
stage.SetStartTimeCode(1); stage.SetEndTimeCode(12); stage.Save()
