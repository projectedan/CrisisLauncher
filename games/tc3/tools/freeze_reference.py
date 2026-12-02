"""Freeze a LOCAL game-derived reference. Never publish or commit out/ contents."""
from pathlib import Path
import hashlib,json,shutil,subprocess,zipfile,datetime
root=Path(__file__).resolve().parents[1]
profile_path=root/'tools/reference_profile.json'
profile=json.loads(profile_path.read_text());identifier=profile['id']
if not identifier or any(c not in 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_' for c in identifier):raise SystemExit('Invalid reference ID')
destination=root/'out/reference'/identifier
if destination.exists():raise SystemExit('Reference exists; use a new ID rather than overwrite it')
def sha(path):
 h=hashlib.sha256()
 with path.open('rb') as f:
  for block in iter(lambda:f.read(1<<20),b''):h.update(block)
 return h.hexdigest()
runtime=root/'out/game/ps2xRuntime';exe=runtime/'ps2EntryRunner.exe'
if not exe.is_file():raise SystemExit('Build the game first')
shaders=[root/'out/vulkan_test'/name for name in ('gs_present.spv','gs_state_fp32.spv','gs_state_fp64.spv')]
if not all(p.is_file() for p in shaders):raise SystemExit('Required shaders missing')
(destination/'runtime').mkdir(parents=True);(destination/'shaders').mkdir()
for p in [exe,*sorted(runtime.glob('*.dll'))]:shutil.copy2(p,destination/'runtime'/p.name)
for p in shaders:shutil.copy2(p,destination/'shaders'/p.name)
if (runtime/'ps2EntryRunner.map').exists():shutil.copy2(runtime/'ps2EntryRunner.map',destination/'ps2EntryRunner.map')
shutil.copy2(profile_path,destination/'profile.json')
names=subprocess.check_output(['rg','--files','--hidden','src','config','tools','third_party','experiments','docs'],cwd=root,text=True).splitlines()
names+=['.gitignore','CLAUDE.md','GOALS.md','HANDOVER.md']
suffixes={'.h','.hpp','.cpp','.c','.inl','.py','.ps1','.bat','.cmd','.json','.toml','.cmake','.cs','.txt','.md','.s','.asm','.inc','.yaml','.yml','.hlsl','.glsl','.patch'}
sources=[]
for name in sorted(set(names)):
 p=root/name;relative=p.relative_to(root)
 if any(part.lower() in {'.git','build','out','generated','__pycache__','node_modules','.venv'} for part in relative.parts):continue
 if not p.is_file() or (p.suffix.lower() not in suffixes and p.name not in {'.gitignore','LICENSE','COPYING','UPSTREAM_COMMIT'}):continue
 sources.append({'path':relative.as_posix(),'sha256':sha(p)})
with zipfile.ZipFile(destination/'source.zip','w',compression=zipfile.ZIP_DEFLATED) as archive:
 for item in sources:archive.write(root/item['path'],item['path'])
(destination/'sources.json').write_text(json.dumps(sources,indent=2)+'\n')
runtime_files=[{'path':p.relative_to(destination).as_posix(),'sha256':sha(p)} for folder in ('runtime','shaders') for p in sorted((destination/folder).iterdir())]
receipt={'id':identifier,'created_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'profile_sha256':sha(profile_path),'source_archive_sha256':sha(destination/'source.zip'),'source_count':len(sources),'runtime_files':runtime_files,'warning':'Local game-derived executable. Never commit, publish or distribute this snapshot.'}
(destination/'receipt.json').write_text(json.dumps(receipt,indent=2)+'\n')
print(json.dumps({'id':identifier,'destination':str(destination),'source_files':len(sources),'runtime_files':len(runtime_files)}))
