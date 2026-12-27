"""Instances must look like the same objects written out one by one.

Run with a Python that has pxr:
    python tests/instancing_render.py make DIRECTORY
Render DIRECTORY/instanced.usda and DIRECTORY/expanded.usda at the same size
with hdue_usd_render, then
    python tests/instancing_render.py check OUTPUT_A OUTPUT_B
"""
from array import array
from pathlib import Path
import sys


def compare(a, b):
    images = []
    for directory in (a, b):
        path = next(Path(directory).glob("cycle-0-*.pfm"))
        with path.open("rb") as file:
            file.readline(); size = tuple(map(int, file.readline().split())); file.readline()
            images.append((size, array("f", file.read())))
    (size, x), (other, y) = images
    assert size == other, "Different image sizes"
    difference = sum(abs(p - q) for p, q in zip(x, y)) / len(x)
    far = sum(abs(p - q) > .1 for p, q in zip(x, y)) / len(x)
    mean = sum(y) / len(y)
    print(f"mean {mean:.4f} difference {difference:.5f} pixels beyond 0.1: {far:.4%}")
    assert mean > .02, "The reference is black"
    assert difference < .03 * mean and far < .004, "Instances differ from expanded meshes"
    print("PASS instancing")


def make(directory):
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade, Vt
    directory.mkdir(parents=True, exist_ok=True)

    def open_stage(name):
        path = directory / name
        path.unlink(missing_ok=True)
        stage = Usd.Stage.CreateNew(str(path))
        UsdGeom.SetStageUpAxis(stage, "Y"); UsdGeom.SetStageMetersPerUnit(stage, 1)
        camera = UsdGeom.Camera.Define(stage, "/Camera")
        camera.CreateFocalLengthAttr(35); camera.CreateHorizontalApertureAttr(24); camera.CreateVerticalApertureAttr(13.5)
        camera.CreateClippingRangeAttr(Gf.Vec2f(.1, 1000))
        camera.AddTranslateOp().Set(Gf.Vec3d(0, 6, 16)); camera.AddRotateXOp().Set(-20)
        sun = UsdLux.DistantLight.Define(stage, "/Sun"); sun.CreateIntensityAttr(3); sun.AddRotateXYZOp().Set(Gf.Vec3f(-50, 30, 0))
        for name, color in (("Red", (.7, .08, .05)), ("Blue", (.05, .1, .7))):
            material = UsdShade.Material.Define(stage, "/Looks/" + name)
            shader = UsdShade.Shader.Define(stage, f"/Looks/{name}/S"); shader.CreateIdAttr("UsdPreviewSurface")
            shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*color))
            shader.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(.6)
            material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), "surface")
        ground = wedge(stage, "/Ground", None, .5); ground.AddScaleOp().Set(Gf.Vec3f(24, .1, 24))
        return stage

    # An asymmetric solid shows wrong rotation, mirroring and winding.
    P = [(-.5, 0, -.5), (.5, 0, -.5), (.5, 0, .5), (-.5, 0, .5), (-.5, 1.2, -.5), (0, 1.2, -.5), (0, .5, .5), (-.5, .5, .5)]
    F = [(0, 1, 2, 3), (4, 7, 6, 5), (0, 4, 5, 1), (1, 5, 6, 2), (2, 6, 7, 3), (3, 7, 4, 0)]

    def wedge(stage, path, looks, color=None):
        mesh = UsdGeom.Mesh.Define(stage, path)
        mesh.CreatePointsAttr([Gf.Vec3f(*p) for p in P]); mesh.CreateFaceVertexCountsAttr([4] * 6)
        mesh.CreateFaceVertexIndicesAttr([i for f in F for i in f]); mesh.CreateSubdivisionSchemeAttr("none")
        normals = []
        for f in F:
            a, b, c = (Gf.Vec3f(*P[i]) for i in f[:3]); normals += [Gf.Cross(b - a, c - a).GetNormalized()] * 4
        mesh.CreateNormalsAttr(normals); mesh.SetNormalsInterpolation("faceVarying")
        if color is not None:
            mesh.CreateDisplayColorAttr([Gf.Vec3f(*(color if hasattr(color, "__len__") else [color] * 3))])
        if looks:
            api = UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()); api.Bind(UsdShade.Material.Get(stage, looks[0]))
            if len(looks) > 1:
                subset = api.CreateMaterialBindSubset("Top", Vt.IntArray([1, 2]))
                UsdShade.MaterialBindingAPI.Apply(subset.GetPrim()).Bind(UsdShade.Material.Get(stage, looks[1]))
        return mesh

    def quaternion(axis, angle):
        return Gf.Quath(Gf.Rotation(Gf.Vec3d(*axis), angle).GetQuat())

    stage, flat = open_stage("instanced.usda"), open_stage("expanded.usda")
    two = ["/Looks/Red", "/Looks/Blue"]
    objects = []   # (looks, color, matrix)

    def author(path, prototypes, indices, positions, turns, scales):
        instancer = UsdGeom.PointInstancer.Define(stage, path)
        instancer.CreatePrototypesRel().SetTargets([Sdf.Path(p) for p in prototypes]); instancer.CreateProtoIndicesAttr(indices)
        instancer.CreatePositionsAttr([Gf.Vec3f(*p) for p in positions]); instancer.CreateOrientationsAttr(turns)
        instancer.CreateScalesAttr([Gf.Vec3f(*s) for s in scales]); return instancer

    def solve(instancer):
        return instancer.ComputeInstanceTransformsAtTime(Usd.TimeCode.Default(), Usd.TimeCode.Default(), UsdGeom.PointInstancer.IncludeProtoXform, UsdGeom.PointInstancer.IgnoreMask)

    # Two prototypes, one with subsets and its own transform; mirrored and
    # hidden instances.
    grid = [(-6 + 2 * (i % 7), 0, -4 + 2.5 * (i // 7)) for i in range(14)]
    first = author("/World/First", ["/World/First/Protos/A", "/World/First/Protos/B"], [i % 2 for i in range(14)], grid,
                   [quaternion((0, 1, .2), 25 * i) for i in range(14)], [((-1 if i % 5 == 3 else 1) * (.6 + .05 * i), .7 + .03 * i, .8) for i in range(14)])
    a = wedge(stage, "/World/First/Protos/A", two); a.AddTranslateOp().Set(Gf.Vec3d(0, .3, 0)); a.AddRotateYOp().Set(40)
    wedge(stage, "/World/First/Protos/B", two[:1])
    UsdGeom.Xformable(first).AddTranslateOp().Set(Gf.Vec3d(0, .1, -1))
    first.CreateInvisibleIdsAttr([4, 9])
    world = UsdGeom.Xformable(first).ComputeLocalToWorldTransform(Usd.TimeCode.Default())
    objects += [(two if i % 2 == 0 else two[:1], None, m * world) for i, m in enumerate(solve(first)) if i not in (4, 9)]
    # A color on every instance.
    colors = [Gf.Vec3f(.8, .6, .05), Gf.Vec3f(.05, .7, .1), Gf.Vec3f(.6, .05, .6)]
    second = author("/World/Second", ["/World/Second/Protos/C"], [0, 0, 0], [(-3, .1, 3.5), (0, .1, 3.5), (3, .1, 3.5)], [quaternion((0, 1, 0), 60 * i) for i in range(3)], [(1, 1, 1)] * 3)
    wedge(stage, "/World/Second/Protos/C", None)
    UsdGeom.PrimvarsAPI(second).CreatePrimvar("displayColor", Sdf.ValueTypeNames.Color3fArray, "varying").Set(colors)
    objects += [(None, colors[i], m) for i, m in enumerate(solve(second))]
    # An instancer inside a prototype.
    outer = author("/World/Third", ["/World/Third/Protos/Group"], [0, 0], [(-6.5, .1, 4), (6.5, .1, 3)], [quaternion((0, 1, 0), 0), quaternion((0, 1, 0), 90)], [(1, 1, 1), (1.3, 1.3, 1.3)])
    UsdGeom.Xform.Define(stage, "/World/Third/Protos/Group")
    inner = author("/World/Third/Protos/Group/Inner", ["/World/Third/Protos/Group/Inner/Protos/D"], [0] * 3, [(0, 0, 0), (0, 1, 0), (0, 2, 0)],
                   [quaternion((0, 1, 0), 45 * i) for i in range(3)], [(.8 - .2 * i,) * 3 for i in range(3)])
    wedge(stage, "/World/Third/Protos/Group/Inner/Protos/D", two[1:])
    objects += [(two[1:], None, m * n) for n in solve(outer) for m in solve(inner)]
    # Native instances of one reference.
    stage.CreateClassPrim("/Native"); wedge(stage, "/Native/Mesh", two)
    for i in range(3):
        prim = UsdGeom.Xform.Define(stage, f"/World/Native{i}"); prim.GetPrim().GetReferences().AddInternalReference("/Native"); prim.GetPrim().SetInstanceable(True)
        prim.AddTranslateOp().Set(Gf.Vec3d(-5 + 5 * i, .1, 6)); prim.AddRotateYOp().Set(70 * i)
        objects.append((two, None, prim.ComputeLocalToWorldTransform(Usd.TimeCode.Default())))
    for i, (looks, color, matrix) in enumerate(objects):
        wedge(flat, f"/World/Object{i}", looks, color).AddTransformOp().Set(matrix)
    stage.Save(); flat.Save()


if __name__ == "__main__":
    make(Path(sys.argv[2])) if sys.argv[1] == "make" else compare(sys.argv[2], sys.argv[3])
