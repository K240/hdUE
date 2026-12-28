"""Reuse the checked cooked MaterialX registry in a Solaris viewport."""
import hashlib
from pathlib import Path
from types import SimpleNamespace
import hou
from pxr import Tf, Usd
from materialx_controls import MaterialXLibrary


class Signal:
    def connect(self, callback):
        pass


class StageRevision:
    """Counts composed changes of one stage, without traversing it."""
    def __init__(self):
        self.stage=None; self.revision=0; self.notice=None

    def _changed(self,notice,sender):
        self.revision+=1

    def current(self,stage):
        if self.stage is None or self.stage!=stage:
            if self.notice: self.notice.Revoke()
            self.stage=stage; self.revision+=1
            # StageContentsChanged also covers layer reloads and muting.
            self.notice=Tf.Notice.Register(Usd.Notice.StageContentsChanged,self._changed,stage)
        return self.revision


class PreparedMaterials:
    def __init__(self,live=None):
        self.model=SimpleNamespace(stage=None,currentFrame=None,signalStageReplaced=Signal(),signalPrimsChanged=Signal())
        self._renderer=None
        self.settings={}
        self.file=None
        self.library=None
        self.embedded={}
        self.applied=None
        self.substrate=None
        self.substrate_file=None
        self.published_error=None
        self.live=live; self.substrate_base=[]
        self.revision=StageRevision(); self.checked=None; self.scans=0

    def publish_error(self,session,api,message):
        self.applied=None
        key=(session,message)
        if key!=self.published_error and api.surfaces(session,{},error=message):
            self.published_error=key

    def GetRendererSetting(self,name):
        return self.settings.get(name)

    def SetRendererSetting(self,name,value):
        self.settings[name]=value

    def sync(self,stage,time,file,session,api,substrate_file=None):
        identity=None
        if file:
            path=Path(hou.expandString(file)).resolve()
            identity=(str(path),path.stat().st_mtime_ns)
        if identity!=self.file:
            self.file=None
            self.library=None
            self.embedded={}
            self.settings={}
            if identity:
                controller=SimpleNamespace(_dataModel=self.model,_stageView=self)
                self.library=MaterialXLibrary(path,controller)
                # Original embedded resources must still match the cooked images.
                import json
                data=json.loads(path.read_text(encoding='utf-8-sig'))
                self.embedded=data.get('embedded_textures',{})
            self.file=identity
        for uri,entry in self.embedded.items():
            if hashlib.sha256(hou.readBinaryFile(uri)).hexdigest()!=entry['sha256']:
                raise ValueError('Embedded texture changed; prepare/import/cook again: '+uri)
        self.model.stage=stage; self.model.currentFrame=time
        self._renderer=session
        substrate_identity=None
        if substrate_file:
            path=Path(hou.expandString(substrate_file)).resolve()
            substrate_identity=(str(path),path.stat().st_mtime_ns)
        if self.live: self.live.tick()
        # The checks below visit every prim in Python. On a stage with thousands
        # of meshes one pass outlasts the polling interval and would run between
        # all UE ticks, so repeat them only after something they read has changed.
        # A failed check never records its key and is retried at every poll.
        key=(self.revision.current(stage),time,identity,substrate_identity,session,bool(self.settings.get('wetMaskPreview',False)),
             tuple(sorted((k,id(v)) for k,v in self.live.entries.items())) if self.live else ())
        if self.applied is not None and key==self.checked: return False
        self.checked=None; self.scans+=1
        if self.library:
            self.library.invalidate()
            if not self.library.sync():
                self.publish_error(session,api,self.library.preparation_error)
                raise ValueError(self.library.preparation_error)
        else:
            from surface_effects import resolve
            try: self.settings['surfaceEffects'],_=resolve(stage,{},time)
            except ValueError as error:
                self.publish_error(session,api,str(error))
                raise
        from substrate_library import SubstrateLibrary
        if self.substrate is None or substrate_identity!=self.substrate_file:
            previous=self.substrate.owned if self.substrate else set()
            self.substrate=SubstrateLibrary(substrate_identity[0] if substrate_identity else None)
            self.substrate_base=list(self.substrate.materials)
            self.substrate.owned=previous; self.substrate_file=substrate_identity; self.applied=None
        if self.live:
            self.substrate.materials=self.substrate_base+list(self.live.entries.values())
        try:
            self.substrate.sync(stage,time,self.library.bound_entries if self.library else {},self.settings)
            if self.live: self.live.wanted=None
        except ValueError as error:
            from substrate_library import NeedsPreparation
            message=str(error)
            if self.live and isinstance(error,NeedsPreparation):
                from prepare_substrate import collect
                records=collect(stage,time,self.library.bound_entries if self.library else {})
                message=self.live.request(records,self.substrate.materials) or message
            self.publish_error(session,api,message)
            raise ValueError(message) from error
        assets=self.settings.get('nativeMaterialAssets',{})
        overrides=self.settings.get('nativeMaterialParameters',{})
        effects=self.settings.get('surfaceEffects',{})
        preview=bool(self.settings.get('wetMaskPreview',False))
        current=(session,assets,overrides,effects,preview)
        if current!=self.applied and api.materials(session,assets,overrides) and api.surfaces(session,effects,preview):
            self.applied=current
            self.published_error=None
            self.checked=key
            return True
        if current==self.applied: self.checked=key
        return False
