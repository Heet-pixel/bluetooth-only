import hashlib,json,sys,shutil
from pathlib import Path
if len(sys.argv)!=2: raise SystemExit('Usage: python publish_release.py PATH_TO_APPLICATION.bin')
p=Path(sys.argv[1]); b=p.read_bytes()
if not b or b[0]!=0xe9 or any(x in p.name.lower() for x in ('bootloader','partition','merged')): raise SystemExit('Select the application binary only')
if len(b)>0x1e0000: raise SystemExit('Binary exceeds proposed 1920 KiB slot; verify partition scheme')
root=Path(__file__).resolve().parent/'website'/'firmware'; root.mkdir(exist_ok=True)
name='buddy-v1.2.2.bin'; shutil.copyfile(p,root/name)
(root/'version.json').write_text(json.dumps(dict(version='1.2.2',file='firmware/'+name,size=len(b),md5=hashlib.md5(b).hexdigest(),sha256=hashlib.sha256(b).hexdigest(),notes=['14 eye expressions','Unique eye per touch','Existing games and Wi-Fi setup']),indent=2))
print('Release prepared. Verify actual OTA slot size and application version before deploying website/.')
