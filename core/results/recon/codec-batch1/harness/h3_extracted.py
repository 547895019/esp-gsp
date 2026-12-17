from unicorn import *
from unicorn.riscv_const import *
from elftools.elf.elffile import ELFFile
from struct import pack
from itertools import product
A=UC_RISCV_REG_A0
class Test:
 def __init__(self,path):
  e=ELFFile(open(path,'rb'));s=e.get_section_by_name('.symtab');u=self.u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32);u.mem_map(0x10000,0x30000);self.calls={}
  for i,n in enumerate(['region_decoder_decode','reusable_region_decoder_release']):
   base=0x10000+i*4096;u.mem_write(base,e.get_section_by_name('.text.'+n).data());rel=e.get_section_by_name('.rela.text.'+n)
   for r in rel.iter_relocations() if rel else []:
    if r['r_info_type']==19:self.calls[base+r['r_offset']]=s.get_symbol(r['r_info_sym']).name
  u.hook_add(UC_HOOK_CODE,self.hook)
 def hook(self,u,p,z,_):
  if p not in self.calls:return
  n=self.calls[p];a,b,c,d,e,f=[u.reg_read(A+i) for i in range(6)];v=0;log=self.log.append
  if n=='decoded_pixel_bytes':v=0 if a==99 else 2;log((n,a))
  elif n=='gsp_image_layout_compute':log((n,a,b,c,d,e));v={1:-13,2:-6}.get(self.q,0);u.mem_write(f,pack('<6I',0,14,0,7,42,63))
  elif n=='malloc':log((n,a));v=0 if self.q==3 else 0x25000
  elif n=='free':log((n,a))
  elif n=='memset':u.mem_write(a,bytes([b])*c);v=a
  elif n=='gsp_codec_decode_region_resume':log((n,a,b,bytes(u.mem_read(c,36)),d));v=-6 if self.q==4 else 0
  else:raise Exception(n)
  u.reg_write(A,v&0xffffffff);u.reg_write(UC_RISCV_REG_PC,p+8)
 def run(self,i,args,q,fmt,dim):
  u=self.u;self.q=q;self.log=[];u.mem_write(0x20000,bytes(1024));u.mem_write(0x20000,pack('<I4xB',0x25000,1));u.mem_write(0x20100,pack('<I28xBBB',0 if dim==3 else 0x26000,5,fmt,3 if fmt==7 else 0));u.mem_write(0x20200,pack('<4H',2,3,0 if dim==1 else 7,0 if dim==2 else 3));u.mem_write(0x20300,b'\xaa'*40)
  if i:u.mem_write(0x20300,pack('<I',0x25000+q))
  for j,t in enumerate(args):u.reg_write(A+j,t)
  u.reg_write(UC_RISCV_REG_SP,0x3f000);u.reg_write(UC_RISCV_REG_RA,0x18000);u.emu_start(0x10000+4096*i,0x18000,count=2000);assert u.reg_read(UC_RISCV_REG_PC)==0x18000
  return None if i else u.reg_read(A),self.log,bytes(u.mem_read(0x20000,1064))
x,y=[Test(f) for f in ['/tmp/recon2/prebuilt_gsp_codec.o','/tmp/recon_build/gsp_codec_unified.o']]
for i in (0,1):
 cases=product(product([0,0x20000],[0,0x20300]),range(2),[0],[0]) if i else product(product([0,0x20000],[0,0x20100],[0,0x20200],[0,0x20300]),range(5),[0,1,2,7,99],range(4));bad=[];total=0
 for t in cases:
  total+=1;a=x.run(i,*t);b=y.run(i,*t)
  if a!=b:bad.append((t,a[:2],b[:2]))
 print(i,total,len(bad),bad[:1])
