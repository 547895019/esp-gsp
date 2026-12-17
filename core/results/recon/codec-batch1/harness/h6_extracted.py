from unicorn import *
from unicorn.riscv_const import *
from elftools.elf.elffile import ELFFile
from itertools import product
from struct import pack
from collections import Counter
A=UC_RISCV_REG_A0;B,R,E,S,D,P=0x10000,0x12000,0x18000,0x20000,0x24000,0x3f000
class VM:
 def __init__(self,path):
  u=self.u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32);u.mem_map(B,0x30000);e=ELFFile(open(path,'rb'));n='.text.gsp_codec_scale_software';u.mem_write(B,e.get_section_by_name(n).data());rowsec=e.get_section_by_name('.text.gsp_codec_scale_row');u.mem_write(R,rowsec.data());sy=e.get_section_by_name('.symtab')
  # mine splits scale_row: load .part.0 right after and let its own relocs point there
  psec=e.get_section_by_name('.text.gsp_codec_scale_row.part.0')
  R2=0
  if psec is not None:
   R2=R+0x1000;u.mem_write(R2,psec.data())
   for z in e.get_section_by_name('.rela.text.gsp_codec_scale_row.part.0').iter_relocations():
    k=z['r_info_type']
    if k in (26,27):
     x=(int.from_bytes(psec.data()[z['r_offset']:z['r_offset']+4],'little'))
     pass  # part.0 has no external relocs in practice
  for z in e.get_section_by_name('.rela'+n).iter_relocations():
   if z['r_info_type']==19:
    t=sy.get_symbol(z['r_info_sym']).name
    if t=='gsp_codec_scale_row':u.mem_write(B+z['r_offset'],pack('<II',R|0x2b7,0x280e7))
    elif t=='gsp_codec_scale_row.part.0' and R2:
     u.mem_write(B+z['r_offset'],pack('<II',R2|0x2b7,0x280e7))
  # wire mine's scale_row entry tail-call to part.0: patch its CALL_PLT
  for z in e.get_section_by_name('.rela.text.gsp_codec_scale_row').iter_relocations():
   if z['r_info_type']==19 and R2:
    # relaxed tail pair at entry+2: auipc t1,<hi20>; jr t1,<lo12>
    va=R+2; delta=R2-va
    hi=((delta+0x800)>>12)&0xfffff; lo=delta-(hi<<12)
    if lo>=0x800: lo-=0x1000; hi=(hi+1)&0xfffff
    insn=int.from_bytes(rowsec.data()[2:6],'little')
    u.mem_write(R+2,pack('<I',(insn&0xfffff)|(hi<<12)))
    j=int.from_bytes(rowsec.data()[6:10],'little')
    u.mem_write(R+6,pack('<I',(j&0xfffff)|((lo&0xfff)<<20)))
  if psec is not None:
   u.hook_add(UC_HOOK_CODE,lambda u,p,z,_:self.trace.append(tuple(u.reg_read(A+i) for i in range(7))),begin=R2,end=R2)
  else:
   u.hook_add(UC_HOOK_CODE,lambda u,p,z,_:self.trace.append(tuple(u.reg_read(A+i) for i in range(7))),begin=R,end=R)
 def run(self,row,fmt,sw,sh,dw,dh,sp,dp,wt):
  u=self.u;self.trace=[];ss=sw*(fmt+2)+sp;ds=dw*(fmt+2)+dp;args=[D,dw,S,S+ss,sw,wt,fmt] if row else [D,dw,dh,ds,S,sw,sh,ss];u.mem_write(S,bytes((i*71+i*i*13+7)%256 for i in range(1024)));u.mem_write(D-8,b'\xa5'*1040);u.mem_write(P,pack('<I',fmt));u.reg_write(UC_RISCV_REG_SP,P);u.reg_write(UC_RISCV_REG_RA,E)
  for j,v in enumerate(args):u.reg_write(A+j,v)
  u.emu_start(R if row else B,E,count=200000);assert u.reg_read(UC_RISCV_REG_PC)==E
  return None if row else u.reg_read(A),self.trace,bytes(u.mem_read(D-8,1040))
x,y=[VM(f) for f in ['/tmp/recon2/prebuilt_gsp_codec.o','/tmp/recon_build/gsp_codec_unified.o']];total=Counter();diff=Counter()
def test(*a):
 k=a[:2];total[k]+=1;l=x.run(*a);r=y.run(*a)
 if l!=r:
  if not diff[k]:print(a,l[1][:2],r[1][:2],l[2][8:20].hex(),r[2][8:20].hex())
  diff[k]+=1
for f,sw,dw,t in product(range(2),[1,2,3,5,8],[1,2,4,7,9],[0,1,64,127,128,191,255]):test(1,f,sw,2,dw,1,0,0,t)
for f,sw,sh,dw,dh,pad in product(range(2),[1,3,6],[1,2,5,8],[1,4,7],[1,3,5,9],[(0,0),(2,4),(1,3)]):test(0,f,sw,sh,dw,dh,*pad,0)
print(total,diff)
