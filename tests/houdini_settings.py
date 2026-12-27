"""Settings node: controls reach the stage; only instances needing edits expand. hython."""
from pathlib import Path
import json, os, sys, tempfile
import hou
from pxr import Gf, Sdf, Usd, UsdGeom, UsdRender

ROOT = Path(__file__).resolve().parents[1]; sys.path.insert(0, str(ROOT / "integrations/houdini/python3.13libs"))
with tempfile.TemporaryDirectory() as folder:
    runtime = Path(folder) / "runtime.json"; runtime.write_text(json.dumps({"version": 1})); os.environ["HDUE_RUNTIME_CONFIG"] = str(runtime)
    path = Path(folder) / "scene.usda"; stage = Usd.Stage.CreateNew(str(path)); UsdGeom.SetStageMetersPerUnit(stage, 1); UsdGeom.SetStageUpAxis(stage, "Y")
    for camera in ("/Camera", "/Shot"): UsdGeom.Camera.Define(stage, camera)
    karma = UsdRender.Settings.Define(stage, "/Render/rendersettings"); karma.CreateResolutionAttr(Gf.Vec2i(1234, 567)); karma.CreateCameraRel().SetTargets(["/Shot"])
    for name in ("Plain", "Edited"): stage.CreateClassPrim("/" + name); UsdGeom.Cube.Define(stage, f"/{name}/Cube")
    stage.GetPrimAtPath("/Edited/Cube").CreateAttribute("hdue:asset", Sdf.ValueTypeNames.String).Set("/Game/HdUE/SM_Nanite.SM_Nanite")
    for name in ("Plain", "Edited"):
        prim = UsdGeom.Xform.Define(stage, "/World/" + name).GetPrim(); prim.GetReferences().AddInternalReference("/" + name); prim.SetInstanceable(True)
    stage.Save()
    import hdue_houdini
    source = hou.node("/stage").createNode("sublayer"); source.parm("filepath1").set(path.as_posix())
    node = hdue_houdini.settings_node(source); assert not node.errors(), node.errors()
    assert all(node.parm(control[0]).parmTemplate().help() for control in hdue_houdini.CONTROLS)
    result = node.stage(); assert result, [(n.path(), n.errors()) for n in node.children()]; settings = result.GetPrimAtPath("/Render/hdUE")
    assert result.GetPrimAtPath("/World/Plain").IsInstance() and not result.GetPrimAtPath("/World/Edited").IsInstance()
    assert settings.GetAttribute("hdUE:lightModel").Get() == "karma" and settings.GetAttribute("hdUE:textureMipmaps").Get() is True
    assert node.evalParmTuple("hdue_resolution") == (1234, 567) and node.evalParm("hdue_camera") == "/Shot"
    node.parm("hdue_camera").set("")
    node.parm("hdue_light_groups").set("key=/Lights/key; sky=/Lights/dome"); node.parm("hdue_gather").set(3); node.parmTuple("hdue_resolution").set((640, 360))
    result = node.stage(); settings = UsdRender.Settings(result.GetPrimAtPath("/Render/hdUE"))
    targets = [t.name for t in UsdRender.Product(result.GetPrimAtPath("/Render/hdUE_product")).GetOrderedVarsRel().GetTargets()]
    assert targets == ["color", "depth", "C_key", "C_sky", "C_emission"], targets
    assert tuple(settings.GetResolutionAttr().Get()) == (640, 360) and str(settings.GetCameraRel().GetTargets()[0]) == "/Camera"
    assert settings.GetPrim().GetAttribute("hdUE:finalGatherQuality").Get() == 3
    # The node added after later edits keeps what the settings node chose.
    from hdue_preparation import ViewportPreparation
    null = source.parent().createNode("null"); null.setInput(0, node)
    final = ViewportPreparation().ensure(null, node); assert not final.errors(), final.errors()
    assert len(UsdRender.Product(final.stage().GetPrimAtPath("/Render/hdUE_product")).GetOrderedVarsRel().GetTargets()) == 5
    # A node saved before these controls keeps the old light units.
    for control in hdue_houdini.CONTROLS:
        group = node.parmTemplateGroup(); group.remove(control[0]); node.setParmTemplateGroup(group)
    group = node.parmTemplateGroup(); group.remove("hdue_picture"); node.setParmTemplateGroup(group); node.node("asset_bridge").cook(force=True)
    assert not node.stage().GetPrimAtPath("/Render/hdUE").HasAttribute("hdUE:lightModel")
print("PASS Houdini settings")
