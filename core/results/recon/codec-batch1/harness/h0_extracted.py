from unicorn import *
from unicorn.riscv_const import *
from elftools.elf.elffile import ELFFile
from struct import pack,unpack_from,pack_into
from itertools import product
import random
B=0x10000; end=0x18000; img=0x20000; dst=0x21000; aux=0x22000; stats=0x23000; src=0x24000; out=0x26000
name='.text.codec_image_cache_decode_with_stats'
def setup(path):
 u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32);u.mem_map(B,0x30000);calls={0x19000:'jpeg'}
 with open(path,'rb') as file:
  e=ELFFile(file);sec=e.get_section_by_name(name);code=bytearray(sec.data());sym=e.get_section_by_name('.symtab')
  for rel in e.get_section_by_name('.rela'+name).iter_relocations():
   pos=rel['r_offset'];t=rel['r_info_type'];n=sym.get_symbol(rel['r_info_sym']).name
   if t==19: calls[B+pos]=n
   if t in (26,27):
    v=unpack_from('<I',code,pos)[0];addr=0x1a000+rel['r_addend'];pack_into('<I',code,pos,v|((addr&~4095) if t==26 else (addr&4095)<<20))
 u.mem_write(B,bytes(code));u.mem_write(0x1a014,pack('<I',0x19000));u.mem_write(0x19000,b'\x82\x80')
 def hook(u,pc,size,ctx):
  if pc not in calls:return
  f=calls[pc];a=[u.reg_read(UC_RISCV_REG_A0+i) for i in range(8)];r=0
  if f=='memcpy':u.mem_write(a[0],bytes(u.mem_read(a[1],a[2])));r=a[0]
  elif f=='esp_timer_get_time':r=10*len(trace);u.reg_write(UC_RISCV_REG_A1,0);trace.append('time')
  elif f in ('jpeg','decode_to_surface_with_stats'):trace.append((f,bytes(u.mem_read(a[0],60)),bytes(u.mem_read(a[1],36))));r=rc
  elif f=='decoded_pixel_bytes':r={0:2,1:3,2:4,3:4,7:2}.get(a[0],0);trace.append((f,a[0]))
  elif f=='gsp_accel_try_scale':trace.append((f,a[:7]));r=acc
  elif f=='gsp_codec_scale_software':trace.append((f,a,u.mem_read(u.reg_read(UC_RISCV_REG_SP),1)[0]))
  else:raise ValueError(f)
  u.reg_write(UC_RISCV_REG_A0,r&0xffffffff);u.reg_write(UC_RISCV_REG_PC,u.reg_read(UC_RISCV_REG_RA) if f=='jpeg' else pc+8)
 u.hook_add(UC_HOOK_CODE,hook);return u
us=list(map(setup,['/tmp/recon2/prebuilt_gsp_codec.o','/tmp/recon_build/gsp_codec.o']))
def run(u):
 trace.clear();u.mem_write(img,bytes(range(60)));u.mem_write(stats,bytes(136));u.mem_write(src,pixels);u.mem_write(out,b'\xa5'*1024)
 def surface(ptr,w,h,pitch,plane):return pack('<5IHHBBHII',ptr,1024,pitch,plane,w+2,w,h,fmt,3 if plane else 0,0,aux if ptr==out else 0,0)
 u.mem_write(dst,surface(out,dw,dh,dw*bpp+pad,512 if alpha else 0));u.mem_write(aux,surface(src,sw,sh,sw*bpp,512 if alpha else 0)+bytes(12)+bytes([scaled,jpeg]))
 for reg,v in [(UC_RISCV_REG_SP,0x3f000),(UC_RISCV_REG_RA,end),(UC_RISCV_REG_A0,stats if enable else 0),(UC_RISCV_REG_A1,img),(UC_RISCV_REG_A2,dst)]:u.reg_write(reg,v)
 u.emu_start(B,end,count=200000);assert u.reg_read(UC_RISCV_REG_PC)==end
 return u.reg_read(UC_RISCV_REG_A0),trace.copy(),u.mem_read(out,1024),u.mem_read(stats,136)
trace=[];bad=total=0
for sw,sh,dw,dh in [(3,2,5,4),(5,4,2,3),(1,1,2,2),(2,2,1,1)]:
 pixels=random.Random(sw).randbytes(1024) if sw!=1 else bytes(1024)
 for fmt,alpha,scaled,jpeg,acc,pad,rc,enable in product([0,1,2,7],[0,1],[0,1],[0,1],[0,1],[0,2],[0,-6],[0,1]):
  bpp={0:2,1:3,2:4,7:2}[fmt];a,b=map(run,us);total+=1
  if a!=b:
   bad+=1
   if bad<4:print('mismatch',fmt,alpha,scaled,jpeg,acc,pad,rc,enable,[i for i in range(4) if a[i]!=b[i]],str(a[1])[:300],str(b[1])[:300])
print('RV32 differential:',total-bad,'/',total);assert not bad
