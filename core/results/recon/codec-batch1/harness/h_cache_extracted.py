from unicorn import *
from unicorn.riscv_const import *
from elftools.elf.elffile import ELFFile
from struct import pack,unpack
from itertools import product
P='gsp_image_probe';G='gsp_codec_probe_geometry_unusable';A='gsp_codec_image_cache_prepare';D='gsp_codec_image_cache_decode';F='gsp_codec_image_cache_release';C='codec_workspace_clear'; names=[P,G,A,D,F,C];addr={n:0x10000+i*4096 for i,n in enumerate(names)}
I,T,O,B,W,H,J,N,E=0x30000,0x30100,0x30200,0x30300,0x30400,0x30500,0x21000,0x22000,0x28000
word=lambda v:pack('<I',v&0xffffffff)
class VM:
 def __init__(self,path):
  u=self.u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32);u.mem_map(0x10000,0x40000);e=ELFFile(open(path,'rb'));sy=e.get_section_by_name('.symtab');self.stubs={};self.codes=[]
  for n in names:
   code=bytearray(e.get_section_by_name('.text.'+n).data());rel=e.get_section_by_name('.rela.text.'+n);refs=[]
   for r in rel.iter_relocations() if rel else []:
    k=r['r_info_type'];i=r['r_offset'];s=sy.get_symbol(r['r_info_sym']).name.replace('merge_part_0','merge.part.0');a=r['r_addend'];
    if k==19:
     target=addr.get(s)
     if not target:
      target=0x24000+4*len(self.stubs);self.stubs[target]=s
     rd=code[i+4]&128;assert not (code[i+5]&15);code[i:i+8]=word(((target+2048)&~4095)|0x2b7)+word(((target&4095)<<20)|(5<<15)|rd|0x67)
    elif k in (26,27):refs.append((i,k,s,a,int.from_bytes(code[i:i+4],'little')))
    else:assert k in (16,17,44,45,51)
   self.codes.append((addr[n],code,refs));u.mem_write(addr[n],bytes(code))
  for x in range(10):self.stubs[0x25000+4*x]='j'+str(x)
  for x in range(3):self.stubs[0x25100+4*x]='p'+str(x)
  for pc in self.stubs:u.mem_write(pc,word(0x8067))
  u.hook_add(UC_HOOK_CODE,self.hook,begin=0x24000,end=0x25200);self.mask=None
 def hook(self,u,pc,sz,_):
  n=self.stubs[pc];a,b,c,d,e,f,g=[u.reg_read(UC_RISCV_REG_A0+i) for i in range(7)];w=u.mem_write;r=self.read;v=0;log=self.log.append;q=self.q
  if n=='memset':w(a,bytes([b])*c);v=a
  elif n=='decoded_pixel_bytes':log(('bpp',a));v={0:2,1:3,2:4,7:2}.get(a,0)
  elif n=='esp_timer_get_time':self.time+=7;v=self.time;u.reg_write(UC_RISCV_REG_A1,v>>32);log('time')
  elif 'stats_merge' in n:log(('merge',a,r(b,128).hex().rstrip('0')))
  elif n=='gsp_image_layout_compute':log(('layout',a,b,c,d,e));w(f,pack('<6I',0,b*4,0,b,b*c*4,b*c*5));v=-13 if q==6 else 0
  elif n=='gsp_image_buffer_alloc':self.alloc+=1;log(('alloc',a,b));v=0 if q==2 or (q==1 and self.alloc==1) else 0x34000+self.alloc*256
  elif n=='malloc':log((n,a));v=0 if q==3 else H
  elif n in ('free','gsp_image_buffer_free','p2','j8'):log((n,a if a<0x40000 else 'stack'))
  elif n=='j3':log((n,a,b,c,d,e));v=q not in (4,5,7);w(f,pack('<H',c if q==8 else a));w(g,pack('<H',d if q==8 else b))
  elif n=='j4':log((n,a,b,c));v=0 if q==9 and not c else 128
  elif n=='j6':log(n)
  elif n=='j7':log((n,r(a,60).hex()));v={4:-13,5:-6}.get(q,0);w(b,word(0x35000) if not v else word(0))
  elif n=='p1':log((n,a,r(b,36).hex()));w(c,word(0x36000));v=-6 if q==5 else 0
  elif n=='codec_image_cache_decode_with_stats':
   self.calls+=1;log(('decode',bool(a),b,r(c,36).hex()));v=-11 if self.calls==1 and q in (9,10) else -6 if q==11 else 0
   if a:w(a,word(self.calls))
  else:raise ValueError(n)
  u.reg_write(UC_RISCV_REG_A0,v&0xffffffff)
 def read(self,p,n):return bytes(self.u.mem_read(p,n))
 def run(self,n,data,codec=2,fmt=0,q=0,mode=0,stats=1,borrow=0,alpha=0,mask=3,wh=(3,4),stream=0,invalid=0):
  u=self.u;w=u.mem_write;self.q=q;self.alloc=self.calls=0;self.log=[];self.time=0xfffffff7
  if self.mask!=mask:
   for base,code,refs in self.codes:
    for i,k,s,add,x in refs:
     target=((J if mask&1 else 0) if 'jpeg' in s else (N if mask&2 else 0))+add
     w(base+i,word((x&4095)|((target+2048)&~4095) if k==26 else (x&0xfffff)|((target&4095)<<20)));u.ctl_remove_cache(base,base+len(code))
   self.mask=mask
  w(J,b''.join(word(0x25000+4*i) for i in range(10)));w(N,b''.join(word(0x25100+4*i) for i in range(3)));w(I,bytes(0x700));w(B,data);w(O,b'\xaa'*16);w(I,pack('<7IHH6B',B,len(data),0,512,0,32,0,*wh,codec,fmt,0,0,0,stream));w(T,pack('<5IHHBB2xII',0x37000,512,6,alpha*24,0,3,4,fmt,0,W if borrow else 0,borrow));w(W,word(0x38000)+bytes(32)+word(0x38100)+word(0x38200)+word(128)+bytes([1,1,int(q==9),int(mode)]));st=0x31000 if stats else 0
  if n==P:args=[B,len(data),O,O+2,O+4]
  elif n==G:args=[I,mode,*unpack('<HH',data[:4])]
  else:args={A:[st,I,T,mode,O],D:[st,I,T],F:[st,W]}[n]
  if invalid:args[invalid-1]=0
  for i,x in enumerate(args):u.reg_write(UC_RISCV_REG_A0+i,x)
  u.reg_write(UC_RISCV_REG_SP,0x4f000);u.reg_write(UC_RISCV_REG_RA,E);u.emu_start(addr[n],E,count=30000);assert u.reg_read(UC_RISCV_REG_PC)==E
  if n==A and self.read(O,4)==word(H):
   u.reg_write(UC_RISCV_REG_A0,st);u.reg_write(UC_RISCV_REG_A1,H);u.reg_write(UC_RISCV_REG_RA,E);u.emu_start(addr[F],E,count=10000);assert u.reg_read(UC_RISCV_REG_PC)==E
  return (u.reg_read(UC_RISCV_REG_A0) if n!=F and not(n==A and self.read(O,4)==word(H)) else None,self.log,self.read(I,0x600))
x,y=[VM(p) for p in ['/tmp/recon2/prebuilt_gsp_codec.o','/tmp/recon_build/gsp_codec_unified.o']];counts={};seen=set()
def check(n,data,**kw):
 a=x.run(n,data,**kw);b=y.run(n,data,**kw);z=counts.setdefault(n,[0,0]);z[1]+=1;z[0]+=a==b
 if a!=b and n not in seen:seen.add(n);print('FIRST',n,kw,data[:16],a[:2],b[:2],[i for i,(l,r) in enumerate(zip(a[2],b[2])) if l!=r][:20])
def image(c,w=9,h=8):
 return {2:b'\xff\xd8\xff\xc0\x00\x0b\x08'+pack('>HH',h&0xffff,w&0xffff),3:b'\x89PNG'+bytes(12)+pack('>II',w,h),5:b'qoif'+pack('>II',w,h)}[c]+bytes(20)
for m in range(256):check(P,b'\xff\xd8\xff'+bytes([m])+image(2)[4:])
for c,i,j in product((2,3,5),(0,1,65535,65536),(0,1,65535,65536)):
 if c==2 and max(i,j)>65535:continue
 for l in (0,15,16,23,24,40):check(P,image(c,i,j)[:l])
for c,m,w,h,f,b in product((2,3,7),(2,5),(1,16,17,65521),(1,16,65535),(0,1,7,9),(15,16)):check(G,pack('<HH',b,16),codec=c,mode=m,wh=(w,h),fmt=f)
for n in (A,D,F):
 for i in ({A:[2,3,5],D:[2,3],F:[2]}[n]):check(n,image(2),invalid=i)
for mask in (3,0,1,2):
 for c,f,q,m in product((2,3,5),(0,1,2,7,9),range(10),(0,1)):check(A,image(c),codec=c,fmt=f,q=q,mode=m,mask=mask,stats=q%2,alpha=int(q==6))
for c,q,b,st in product((2,3,5),range(12),(0,1),(0,1)):check(D,image(c),codec=c,q=q,borrow=b,stats=st)
for m,st in product((0,1),(0,1)):check(F,image(2),mode=m,stats=st)
for c in (2,3,5):
 for data in (image(c,3,4),bytes(20),image(c)):check(A,data,codec=c,stream=1)
print(counts)
