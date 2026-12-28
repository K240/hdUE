"""Light groups, alpha and depth from husk.

    python tests/light_groups.py make DIRECTORY
    husk -R HdUEHoudiniRendererPlugin -s /Render/hdUE DIRECTORY/groups.usda   (writes groups.exr)
    python tests/light_groups.py check DIRECTORY/groups.exr      (needs OpenEXR and numpy)
"""
from pathlib import Path
import sys


def make(directory):
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdRender, UsdShade
    directory.mkdir(parents=True, exist_ok=True); path = directory / "groups.usda"; path.unlink(missing_ok=True)
    stage = Usd.Stage.CreateNew(str(path)); UsdGeom.SetStageUpAxis(stage, "Y"); UsdGeom.SetStageMetersPerUnit(stage, 1)
    camera = UsdGeom.Camera.Define(stage, "/Camera"); camera.CreateFocalLengthAttr(35); camera.CreateHorizontalApertureAttr(24); camera.CreateVerticalApertureAttr(12)
    camera.CreateClippingRangeAttr(Gf.Vec2f(.1, 1000)); camera.AddTranslateOp().Set(Gf.Vec3d(0, 1.5, 9))
    def material(name, color, emission):
        out = UsdShade.Material.Define(stage, "/Looks/" + name); shader = UsdShade.Shader.Define(stage, f"/Looks/{name}/S"); shader.CreateIdAttr("UsdPreviewSurface")
        shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*color)); shader.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*emission))
        shader.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(.7); out.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), "surface"); return out
    def bind(prim, look): UsdShade.MaterialBindingAPI.Apply(prim.GetPrim()).Bind(look)
    gray, glow = material("Gray", (.5, .5, .5), (0, 0, 0)), material("Glow", (.2, .2, .2), (0, 2, 0))
    floor = UsdGeom.Cube.Define(stage, "/Floor"); floor.CreateSizeAttr(1); floor.AddTranslateOp().Set(Gf.Vec3d(0, -.1, 0)); floor.AddScaleOp().Set(Gf.Vec3f(6, .2, 3)); bind(floor, gray)
    ball = UsdGeom.Sphere.Define(stage, "/Ball"); ball.CreateRadiusAttr(.8); ball.AddTranslateOp().Set(Gf.Vec3d(-1.2, .8, 0)); bind(ball, gray)
    lamp = UsdGeom.Sphere.Define(stage, "/Lamp"); lamp.CreateRadiusAttr(.4); lamp.AddTranslateOp().Set(Gf.Vec3d(1.2, 1, 0)); bind(lamp, glow)
    key = UsdLux.DistantLight.Define(stage, "/Lights/key"); key.CreateIntensityAttr(2); key.CreateColorAttr(Gf.Vec3f(1, .2, .1)); key.AddRotateXYZOp().Set(Gf.Vec3f(-45, 40, 0))
    dome = UsdLux.DomeLight.Define(stage, "/Lights/dome"); dome.CreateIntensityAttr(.4); dome.CreateColorAttr(Gf.Vec3f(.1, .2, 1))
    dome.GetPrim().CreateAttribute("inputs:hdue:visibleBackground", Sdf.ValueTypeNames.Bool).Set(False)
    settings = UsdRender.Settings.Define(stage, "/Render/hdUE"); settings.CreateResolutionAttr(Gf.Vec2i(800, 400)); settings.CreateCameraRel().SetTargets(["/Camera"])
    product = UsdRender.Product.Define(stage, "/Render/Product"); product.CreateProductNameAttr((directory / "groups.exr").as_posix()); settings.CreateProductsRel().SetTargets([product.GetPath()])
    for name, source, kind in (("C", "color", "color4f"), ("C_key", "C_key", "color3f"), ("C_sky", "C_sky", "color3f"), ("C_emission", "C_emission", "color3f"), ("depth", "depth", "float")):
        var = UsdRender.Var.Define(stage, "/Render/Vars/" + name); var.CreateDataTypeAttr(kind); var.CreateSourceNameAttr(source); var.CreateSourceTypeAttr("raw")
        var.GetPrim().CreateAttribute("driver:parameters:aov:name", Sdf.ValueTypeNames.String).Set(name)
        product.GetOrderedVarsRel().AddTarget(var.GetPath()) if product.GetOrderedVarsRel() else product.CreateOrderedVarsRel().SetTargets([var.GetPath()])
    for name, kind, value in (("lightGroups", "String", "sky=/Lights/dome"), ("transparentBackground", "Bool", True), ("warmupFrames", "Int", 48)):
        settings.GetPrim().CreateAttribute("hdUE:" + name, getattr(Sdf.ValueTypeNames, kind)).Set(value)
    stage.SetMetadata("renderSettingsPrimPath", "/Render/hdUE"); stage.Save()


def check(path):
    import numpy as np, OpenEXR
    parts = {part.name(): part.channels for part in OpenEXR.File(path, separate_channels=True).parts}
    print({name: sorted(channels) for name, channels in parts.items()})
    def layer(name, letters="RGB"):
        found = {channel.rsplit(".", 1)[-1]: data for channel, data in parts[name].items()}
        return np.stack([found[c].pixels.astype(float) for c in letters], -1)
    beauty, key, sky, emission = (layer(n) for n in ("C", "C_key", "C_sky", "C_emission")); alpha = layer("C", "A")[..., 0]
    for name, image in (("beauty", beauty), ("key", key), ("sky", sky), ("emission", emission)): print(name, image.mean((0, 1)).round(4))
    residual = np.abs(key + sky + emission - beauty).mean() / beauty.mean(); print("residual", round(residual, 4), "alpha", alpha.min(), alpha.mean().round(4), alpha.max())
    assert residual < .05, "The groups do not add up"
    assert key[..., 2].mean() < key[..., 0].mean() < 100 and emission[..., 1].mean() > 5 * emission[..., 0].mean(), "Wrong lights in a group"
    assert alpha[2, 2] == 0 and alpha[250, 260] == 1 and ((alpha > .1) & (alpha < .9)).sum() > 100, "Alpha is no antialiased coverage"
    assert np.abs(beauty[2, 2]).max() < .01 and np.abs(sky[2, 2]).max() < .01, "The environment shows behind a transparent background"
    print("PASS light groups")


if __name__ == "__main__":
    make(Path(sys.argv[2])) if sys.argv[1] == "make" else check(sys.argv[2])
