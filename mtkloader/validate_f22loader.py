import gzip, struct, hashlib, json, os
from pathlib import Path
# F22_ROOT: the folder holding firmware/f22pro (never in git); by default the first one up from here
base=Path(os.environ['F22_ROOT']) if os.environ.get('F22_ROOT') else next(d for d in Path(__file__).resolve().parents if (d/'firmware/f22pro').is_dir())
p=Path(__file__).resolve().parent
k=Path(os.environ.get('XNU_SRC') or p.parent/'xnu-src/xnu-8796.121.2')/'BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837.unstripped'
d=k.read_bytes(); magic,_,_,_,ncmds,sz,_,_=struct.unpack_from('<8I',d)
assert magic==0xfeedfacf and 32+sz<=len(d)
off=32; symbols={}; segments=[]; entry=0
for _ in range(ncmds):
 cmd,size=struct.unpack_from('<II',d,off); assert size>=8 and off+size<=32+sz
 if cmd==0x19:
  name,va,mem,fileoff,filesz=struct.unpack_from('<16s4Q',d,off+8)
  if mem:
   pa=(va+0xc0000000-0xfffffff004000000)&((1<<64)-1)
   assert 0xc0000000<=pa and pa+mem<=0xf0000000 and filesz<=mem and fileoff+filesz<=len(d)
   segments.append({'name':name.rstrip(b'\0').decode(),'pa':hex(pa),'length':mem})
 if cmd==5: entry=struct.unpack_from('<Q',d,off+16+32*8)[0]
 if cmd==2:
  symoff,nsym,stroff,strsize=struct.unpack_from('<4I',d,off+8)
  assert symoff+nsym*16<=len(d) and stroff+strsize<=len(d)
  for i in range(nsym):
   idx,kind,sect,desc,value=struct.unpack_from('<IBBHQ',d,symoff+i*16)
   assert idx<strsize
   name=d[stroff+idx:d.index(b'\0',stroff+idx,stroff+strsize)].decode()
   symbols[name]=value
 off+=size
for required in ['_loader_stub_slot','_loader_log','_loader_log_len','_gic_v3_irq_cpu_init']:
 assert symbols.get(required),required
assert entry and any(int(s['pa'],16)<=((entry+0xc0000000-0xfffffff004000000)&((1<<64)-1))<int(s['pa'],16)+s['length'] for s in segments)
for line in (p/'f22loader.map').read_text().splitlines():
 if line.endswith('__loader_end = .'): assert int(line.split()[0],16)<=0x400c0000
stock=(base/'firmware/f22pro/patched/boot_a-rooted-current.img').read_bytes()
image=(base/'firmware/f22pro/patched/boot_a-xnu.img').read_bytes()
def parts(im):
 ks,_,rs,_,ss,_,_,page,ver=struct.unpack_from('<9I',im,8); assert ver==2
 rdos=struct.unpack_from('<I',im,1632)[0];dtbs=struct.unpack_from('<I',im,1648)[0]
 at=page; result=[]
 for length in (ks,rs,ss,rdos,dtbs):
  result.append(im[at:at+length]); at+=(length+page-1)//page*page
 return result
sp,ip=parts(stock),parts(image)
assert sp[1:]==ip[1:], 'rooted Android ramdisk/DTB changed'
blob=gzip.decompress(ip[0]); android=gzip.decompress(sp[0]); assert blob[0x40000:0x40000+len(android)]==android
payload_off=struct.unpack_from('<Q',blob,0x30)[0]; assert blob[payload_off:]==(p/'f22payload.bin').read_bytes()
result={'checkpoint':int(os.environ.get('CHECKPOINT','1')),'kernel_sha256':hashlib.sha256(d).hexdigest(),'boot_sha256':hashlib.sha256(image).hexdigest(),'entry_va':hex(entry),'segments':segments,'mandatory_symbols':'PASS','unchanged_android_kernel_ramdisk_dtb':'PASS','loader_memory_limit':'PASS'}
(base/'logs/f22pro/xnu-image-validation.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps(result,indent=2))
