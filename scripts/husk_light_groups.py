"""Print the frame count and the light group outputs of a render, one per line.

    python husk_light_groups.py FILE SETTINGS FRAMES      (SETTINGS '-' for the file's own, FRAMES 0 for its range)
"""
import os
import sys

if os.environ.get("HFS"): os.add_dll_directory(os.path.join(os.environ["HFS"], "bin"))
from pxr import Usd, UsdRender

path, settings, frames = sys.argv[1], sys.argv[2], int(sys.argv[3])
stage = Usd.Stage.Open(path, Usd.Stage.LoadNone)
if not frames:
    frames = int(stage.GetEndTimeCode() - stage.GetStartTimeCode()) + 1 if stage.HasAuthoredTimeCodeRange() else 1
prim = stage.GetPrimAtPath(settings) if settings != "-" else UsdRender.Settings.GetStageRenderSettings(stage).GetPrim()
print(frames)
names = set()
for product in UsdRender.Settings(prim).GetProductsRel().GetForwardedTargets() if prim else ():
    for target in UsdRender.Product(stage.GetPrimAtPath(product)).GetOrderedVarsRel().GetForwardedTargets():
        var = stage.GetPrimAtPath(target)
        for name in ("sourceName", "driver:parameters:aov:name"):
            value = var.GetAttribute(name).Get() if var.HasAttribute(name) else None
            # The delegate draws a group for every output of this name.
            if value and str(value).startswith("C_"): names.add(str(value))
print("\n".join(sorted(names)))
