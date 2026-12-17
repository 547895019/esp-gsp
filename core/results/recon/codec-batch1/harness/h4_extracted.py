from unicorn import *
from unicorn.riscv_const import *
from elftools.elf.elffile import ELFFile
from struct import pack,unpack
from itertools import product
from collections import Counter
A=UC_RISCV_REG_A0;C,I,R,O,T=0x20000,0x20100,0x20200,0x20300,0x21000
names=['region_decoder_decode','reusable_region_decoder_decode','reusable_region_decoder_release','checkpoint_clock_rebase'];events=Counter()
class VM:
 def __init__(self,path):
  e=ELFFile(open(path,'rb'));sy=e.get_section_by_name('.symtab');u=self.u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32);u.mem_map(0x10000,0x30000);self.calls={};self.w=u.mem_write;self.r=lambda p,n:bytes(u.mem_read(p,n))
  for i,n in enumerate(names):
   base=0x10000+i*4096;self.w(base,e.get_section_by_name('.text.'+n).data());rel=e.get_section_by_name('.rela.text.'+n)
   for z in rel.iter_relocations() if rel else []:
    if z['r_info_type']==19:self.calls[base+z['r_offset']]=sy.get_symbol(z['r_info_sym']).name
  for pc in self.calls:u.hook_add(UC_HOOK_CODE,self.hook,begin=pc,end=pc)
 def hook(self,u,p,z,_):
  n=self.calls[p];a,b,c,d,e,f=[u.reg_read(A+i) for i in range(6)];v=0;q=self.q;log=self.trace.append;w=self.w;r=self.r;events[n]+=1
  if n==names[3]:u.reg_write(UC_RISCV_REG_RA,p+8);u.reg_write(UC_RISCV_REG_PC,0x13000);return
  if n=='decoded_pixel_bytes':v=0 if a==99 else 2;log((n,a))
  elif n=='gsp_image_layout_compute':log((n,a,b,c,d,e));w(f,pack('<6I',0,b*2,0,b,b*c*2,b*c*3));v={1:-13,2:-6}.get(q,0)
  elif n in ('malloc','realloc'):log((n,a,b if n=='realloc' else 0));v=0 if q==3 else 0x25000
  elif n=='free':log((n,a))
  elif n=='memset':w(a,bytes([b])*c);v=a
  elif n=='memcpy':w(a,r(b,c));v=a
  elif n=='heap_caps_get_total_size':log((n,a));v=0 if q==5 else 8192
  elif n=='heap_caps_calloc':log((n,a,b,c));v=0 if q==6 else T
  elif n=='gsp_codec_decode_region_resume':
   log((n,a,b,r(c,36),d,r(d,272) if d else None));v=-6 if q==4 else 0
   if d:
    _,y,_,h=unpack('<4H',r(b,8));w(d,pack('<H',y+h)+bytes([y%256+1])*(270 if r(a+32,1)==b'\x05' else 34))
  else:raise ValueError(n)
  u.reg_write(A,v&0xffffffff);u.reg_write(UC_RISCV_REG_PC,p+8)
 def run(self,i,args,q=0):
  u=self.u;self.q=q;self.trace=[]
  for j,a in enumerate(args):u.reg_write(A+j,a)
  u.reg_write(UC_RISCV_REG_SP,0x3f000);u.reg_write(UC_RISCV_REG_RA,0x18000);u.emu_start(0x10000+4096*i,0x18000,count=10000);assert u.reg_read(UC_RISCV_REG_PC)==0x18000
  return None if i==2 else u.reg_read(A),self.trace,self.r(C,0x400),self.r(T,2400)
x,y=[VM(f) for f in ['/tmp/recon2/prebuilt_gsp_codec.o','/tmp/recon_build/gsp_codec_unified.o']];tot=Counter();bad=Counter()
def write(p,b):x.w(p,b);y.w(p,b)
def reset(codec,fmt,dim=0):
 write(C,bytes(1024));write(T,bytes(2400));write(I,pack('<5I8xHHBBB',0 if dim==3 else 0x26000,1024,7,0,0x27000,64,128,codec,fmt,3 if fmt==7 else 0));write(R,pack('<4H',2,3,0 if dim==1 else 7,0 if dim==2 else 3));write(O,b'\xaa'*40)
def check(k,i,args,q=0):
 a=x.run(i,args,q);b=y.run(i,args,q);tot[k]+=1
 if a!=b:
  if not bad[k]:print('FIRST',k,args,q,a[0],b[0],str(a[1])[:200],str(b[1])[:200],[[j for j,(s,t) in enumerate(zip(a[h],b[h])) if s!=t][:16] for h in (2,3)])
  bad[k]+=1
for i in (0,1):
 for args,q,fmt,dim in product(product([0,C],[0,I],[0,R],[0,O]),range(5),[0,1,2,7,99],range(4)):
  reset(5,fmt,dim);check(names[i],i,args,q)
for codec,q in product((1,5,8,9,2,4,10),range(7)):
 reset(codec,7);check('allocation',1,[C,I,R,O],q)
for codec,clock in product((1,5,8,9),(20,0xfffffffd,0xfffffffe,0xffffffff)):
 reset(codec,7)
 for step,row in enumerate([0,3,6,9,12,15,18,21,24,27,12,15,4,0,33,36]):
  write(R,pack('<4H',2,row,7+step%3,3));write(O,b'\xaa'*40)
  if step==8:write(C+16,pack('<I',clock))
  if step==14:write(I+8,pack('<I',99))
  check('sequence',1,[C,I,R,O],4 if step==12 else 0)
  write(O+48,b'\xaa'*24);check('busy',1,[C,I,R,O+48]);check('release',2,[C,O])
print(tot,'total',sum(tot.values()),'mismatches',bad,'rebase calls',events[names[3]]);assert not bad
