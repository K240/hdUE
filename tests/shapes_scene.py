# Implicit surfaces and curves of every basis: python tests/shapes_scene.py FILE.usda, then compare hdUE with husk -R BRAY_HdKarma.
import sys
from pxr import Usd,UsdGeom,UsdLux,Gf,Vt
s=Usd.Stage.CreateNew(sys.argv[1]); UsdGeom.SetStageUpAxis(s,'Y'); UsdGeom.SetStageMetersPerUnit(s,1)
c=UsdGeom.Camera.Define(s,'/Camera'); c.CreateFocalLengthAttr(35); c.CreateHorizontalApertureAttr(24); c.CreateVerticalApertureAttr(12); c.CreateClippingRangeAttr(Gf.Vec2f(.1,1000)); c.AddTranslateOp().Set(Gf.Vec3d(0,4,16)); c.AddRotateXOp().Set(-13)
l=UsdLux.DistantLight.Define(s,'/Sun'); l.CreateIntensityAttr(3); l.AddRotateXYZOp().Set(Gf.Vec3f(-50,30,0))
def put(k,x,z=0):
    k.AddTranslateOp().Set(Gf.Vec3d(x,1,z)); k.AddRotateXYZOp().Set(Gf.Vec3f(20,30,0)); k.CreateDisplayColorAttr([Gf.Vec3f(.7,.4,.1)])
a=UsdGeom.Cube.Define(s,'/World/Cube'); a.CreateSizeAttr(1.4); put(a,-4)
a=UsdGeom.Sphere.Define(s,'/World/Sphere'); a.CreateRadiusAttr(.8); put(a,-2)
a=UsdGeom.Cylinder.Define(s,'/World/Cylinder'); a.CreateRadiusAttr(.5); a.CreateHeightAttr(1.6); a.CreateAxisAttr('Y'); put(a,0)
a=UsdGeom.Cone.Define(s,'/World/Cone'); a.CreateRadiusAttr(.7); a.CreateHeightAttr(1.5); a.CreateAxisAttr('Y'); put(a,2)
a=UsdGeom.Capsule.Define(s,'/World/Capsule'); a.CreateRadiusAttr(.4); a.CreateHeightAttr(1); a.CreateAxisAttr('X'); put(a,4)
def curve(n,t,basis,wrap,cnt,pts,w,wi,col=None,ci=None):
    q=UsdGeom.BasisCurves.Define(s,'/World/'+n); q.CreateTypeAttr(t); q.CreateWrapAttr(wrap)
    if basis: q.CreateBasisAttr(basis)
    q.CreateCurveVertexCountsAttr(cnt); q.CreatePointsAttr([Gf.Vec3f(*p) for p in pts]); q.CreateWidthsAttr(w); q.SetWidthsInterpolation(wi)
    q.CreateDisplayColorAttr(col or [Gf.Vec3f(.1,.5,.7)])
    if ci: UsdGeom.PrimvarsAPI(q).GetPrimvar('displayColor').SetInterpolation(ci)
y=.4
curve('Linear','linear',None,'nonperiodic',[4,3],[(-5,y,3),(-4.5,y+1,3),(-4,y,3),(-3.5,y+1,3),(-5,y+1.5,3),(-4,y+1.4,3),(-3.4,y+1.8,3)],[.1,.2],'uniform')
curve('Bspline','cubic','bspline','nonperiodic',[6],[(-3,y,3),(-2.6,y+1.5,3),(-2.2,y,3),(-1.8,y+1.5,3),(-1.4,y,3),(-1,y+1.5,3)],[.05,.1,.2,.05],'varying')
curve('Bezier','cubic','bezier','nonperiodic',[7],[(-.6,y,3),(-.5,y+1.5,3),(0,y+1.5,3),(.2,y+.7,3),(.4,y,3),(.9,y,3),(1,y+1.5,3)],[.12],'constant',[Gf.Vec3f(1,0,0),Gf.Vec3f(0,1,0),Gf.Vec3f(0,0,1)],'varying')
curve('Catmull','cubic','catmullRom','pinned',[4],[(1.4,y,3),(1.8,y+1.4,3),(2.3,y+.3,3),(2.8,y+1.2,3)],[.02,.2,.2,.02],'vertex')
curve('Ring','cubic','bspline','periodic',[4],[(3.2,y,3),(4.6,y,3),(4.6,y+1.4,3),(3.2,y+1.4,3)],[.15],'constant')
g=UsdGeom.Mesh.Define(s,'/World/Ground'); g.CreatePointsAttr([(-20,0,10),(20,0,10),(20,0,-20),(-20,0,-20)]); g.CreateFaceVertexCountsAttr([4]); g.CreateFaceVertexIndicesAttr([0,1,2,3]); g.CreateSubdivisionSchemeAttr('none')
s.Save()
