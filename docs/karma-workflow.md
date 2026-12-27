# Rendering a Karma scene with hdUE

What to know when hdUE (Lumen) renders a Solaris scene that was made for Karma. Setup and all settings are in the [README](../README.md). Figures are measurements from small test scenes and one large outdoor scene with characters; treat them as a guide.

## Rules

1. **Choose the light units first.** Use `Light units = Karma` for new scenes. Scenes lit in an earlier hdUE keep `hdUE (legacy)`, or `-LightModel hdue` in `Render-Husk.ps1`. The wrong choice makes a RectLight about 2 times, and a DistantLight with an angle and without `normalize` about 2,000 times, too bright or too dark.
2. **Do not match brightness with the overall exposure.** Compare one light at a time with Karma.
3. **Render a sequence in one husk run.** Starting Unreal and settling Lumen happen once, before the first picture. A single picture multiplied by the frame count therefore overestimates the time several times over.
4. **Render each camera cut in its own run.** After a large camera jump within a run, the next few pictures can be too dark.
5. **Judge brightness in husk's pictures.** The viewport shows Lumen while it settles; the same frame can differ by about 3.5%.

## Building the stage

| Subject | Recommendation |
|---|---|
| Materials | Always add a UsdPreviewSurface (base color, roughness, metallic, normal, opacity, emission). Without a prepared library, a MaterialX-only material is approximated |
| Procedural patterns | Bake MaterialX noise and similar graphs to images. Approximated patterns made one sunlit scene about 20% brighter than Karma |
| Images | Use one path for one image; it is then loaded once. Colors are sRGB, everything else raw. Lower `Max texture resolution` when video memory runs out |
| Repeated objects | PointInstancer or instanceable references, not copied meshes |
| Moving objects | Keep them in other prims than the still ones |
| Wires and ropes | BasisCurves work. Lower `primvars:hdue:curveSides` to 4–6 for distant ones |
| Sun | DistantLight. Its `angle` sets the softness of shadows |
| Sky | DomeLight with a 2:1 HDR image. Keep its diffuse and specular multipliers at 1. To keep the light and hide the image, set `inputs:hdue:visibleBackground = false` on every dome |
| Disk and cylinder lights | Approximations, 0.94–0.98 of Karma's brightness. Use rect or sphere lights where the shape of a shadow matters |
| Camera | Perspective and centered. Orthographic cameras and aperture offsets are errors |

Shadow of a thin wire, as the darkening of the ground below it:

| Sun angle | Karma | hdUE |
|---|---|---|
| 1.38° | 25.4% | 29.0% |
| 6° | 9.6% | 9.8% |

## Output

- **Transparent background.** Alpha covers opaque and cut-out geometry. Translucent surfaces with only the background behind them (glass, smoke) have alpha 0. The environment is left out of the colors, which are premultiplied: do not multiply them by alpha again, and composite with `picture + sky * (1 - alpha)`.
- **Lumen frames.** Use 32–64 for final pictures.
- **Time.** `renderTime` in the EXR file is in seconds. It includes the scene update and settling, not the start of Unreal.

### One picture per light

`hdUE:lightGroups` writes `C_<name>` and `C_emission` beside `C`. The groups add up to `C` within 0.2–2%. Use it for single pictures only. In a sequence Lumen settles again for every group of every picture, which costs most of hdUE's speed advantage over Karma, and `C` came out about 2.6% darker from the second picture on. `Render-Husk.ps1` therefore stops before a sequence with outputs named `C_*`; `-AllowLightGroups` renders it anyway.

For a sequence, render once per light instead:

1. Make one USD file per light or group of lights that sublayers the shot and sets the other lights to `active = false`.
2. Render each file as a whole sequence.
3. Add the pictures.

Every picture also contains the light of emissive materials, so adding them counts it more than once. Where it matters, render one more file with only the emission, subtract it from each of the others, then add everything. In that file set `inputs:intensity` of every light to a tiny value such as 0.000001 instead of making the lights inactive: a scene without any light is rendered with a bright default light.

Against the light groups of the same frames, the sun differed by less than 0.02% and the sky by about 1%.

Outdoor scene, 1280×720, GeForce RTX 4070 Ti. The two runs were measured over 60 frames, the other rows extrapolated from five:

| Method | One frame | 60 frames |
|---|---|---|
| All lights together | 1.5 s | 1 min 40 s |
| Two runs, sun and sky | 2 × 1.6 s | 3 min 25 s |
| Light groups, three lights and emission | 19 s | 19 min 30 s |

Starting and settling take about 10 seconds of each run and are included in the last column.

## Leave to Karma

- Volumes, points, and large amounts of hair.
- Pictures that depend on refraction or caustics.
- Normal, albedo, and ID outputs. hdUE writes color, depth, and light groups.
- Light linking, IES profiles, and portals.

## Troubleshooting

- **Something is missing or looks different.** With the settings node's viewport open, `hdue_houdini._host.api.report()` lists approximated and unsupported prims with a remedy for each.
- **`Houdini or husk is already running`.** `Render-Husk.ps1` runs alone; wait for the other render to end.
- **Blue is about 2% lower than in Karma.** Known; the cause has not been found.
