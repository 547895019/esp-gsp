from unicorn import *
from unicorn.riscv_const import *
from elftools.elf.elffile import ELFFile
from struct import pack
from itertools import product
from collections import Counter
A=UC_RISCV_REG_A0;B,I,D,S,X,Y,E=0x10000,0x20000,0x20100,0x20200,0x22000,0x23000,0x18000
W=lambda v:pack('<I',v&0xffffffff)
class VM:
 def __init__(self,path):
  u=self.u=Uc(UC_ARCH_RISCV,UC_MODE_RISCV32);u.mem_map(B,0x30000);self.w=w=u.mem_write;self.r=lambda a,b:bytes(u.mem_read(a,b));self.calls={};self.rel=[];self.mask=-1
  e=ELFFile(open(path,'rb'));sy=e.get_section_by_name('.symtab');n='decode_to_surface_with_stats';code=e.get_section_by_name('.text.'+n).data();w(B,code);jt=e.get_section_by_name('.rela.rodata.'+n)
  if jt:
   for z in jt.iter_relocations():w(0x16000+z['r_offset'],W(B+sy.get_symbol(z['r_info_sym'])['st_value']))
  for z in e.get_section_by_name('.rela.text.'+n).iter_relocations():
   k=z['r_info_type'];i=z['r_offset'];s=sy.get_symbol(z['r_info_sym']);t=s.name
   if k==19:self.calls[B+i]=t
   elif k in (26,27):
    if t.startswith('.LC'):w(0x17000+s['st_value'],e.get_section(s['st_shndx']).data()[s['st_value']:].split(b'\0')[0]+b'\0')
    self.rel.append((B+i,k,t,s['st_value'],int.from_bytes(code[i:i+4],'little')))
   else:assert k in (16,17,44,45,51)
  for i,t in enumerate(['png','jpeg1','jpeg2','jpeg3','jpeg4','jpeg5','jpeg6','jpeg7','jpeg8','jpeg9']):
   pc=0x19000+4*i;self.calls[pc]=t
   w((0x15000 if t=='png' else 0x14000)+4*(i if t=='png' else (i-1)),W(pc))
  for pc in self.calls:u.hook_add(UC_HOOK_CODE,self.hook,begin=pc,end=pc)
  for pc in self.calls:self.w(pc,W(0x8067))
 def hook(self,u,p,sz,_):
  t=self.calls[p];a,b,c,d,e,f,g=[u.reg_read(A+i) for i in range(7)];r=self.r;v=self.rc;log=self.trace.append
  if t=='memcpy':assert c<=512;self.w(a,r(b,c));v=a;log((t,a,b,c))
  elif t=='decoded_pixel_bytes':v={0:2,1:3,2:4,3:4,7:2}.get(a,0);log((t,a))
  elif t=='esp_log_timestamp':v=42;log(t)
  elif t=='esp_log':
   text=lambda a:r(a,180).split(b'\0')[0];log((t,a,text(b),text(c),d,text(e),f,g if b'codec=' in text(c) else None));v=0
  elif t.startswith('jpeg'):v=self.rc;log((t,a,b,c))
  else:log((t,a,b,c if 'jpeg' in t else None))
  u.reg_write(A,v&0xffffffff);u.reg_write(UC_RISCV_REG_PC,p+8 if p<0x19000 else u.reg_read(UC_RISCV_REG_RA))
 def run(self,img,dst,st,rc,mask,null):
  u=self.u;w=self.w;self.trace=[];self.rc=rc
  if mask!=self.mask:
   for p,k,t,s,x in self.rel:
    a={'gsp_codec_jpeg_provider':0x14000 if mask&1 else 0,'gsp_codec_png_provider':0x15000 if mask&2 else 0,'.L122':0x16000}.get(t,0x17000+s)
    w(p,W((x&4095)|((a+2048)&~4095) if k==26 else (x&0xfffff)|((a&4095)<<20)))
   u.ctl_remove_cache(B,B+4096);self.mask=mask
  w(I,img);w(D,dst);w(S,bytes([255 if st==2 else 0])*144);w(X,bytes(range(256))*2);w(Y,b'\xaa'*512)
  for j,a in enumerate([I,D,S if st else 0]):u.reg_write(A+j,0 if j==null else a)
  u.reg_write(UC_RISCV_REG_SP,0x3f000);u.reg_write(UC_RISCV_REG_RA,E);
  try: u.emu_start(B,E,count=5000)
  except Exception as ex: print('EXC',hex(u.reg_read(UC_RISCV_REG_PC)),ex,'ra',hex(u.reg_read(UC_RISCV_REG_RA))); raise
  assert u.reg_read(UC_RISCV_REG_PC)==E
  return u.reg_read(A),self.trace,self.r(S,144),self.r(X,512),self.r(Y,512)
x,y=[VM(p) for p in ['/tmp/recon2/prebuilt_gsp_codec.o','/tmp/recon_build/gsp_codec_unified.o']];tot=Counter();bad=Counter();ok=Counter()
def test(group,fmt=0,h=3,sp=0,dp=0,ap=0,case=0,st=1,codec=0,rc=0,mask=3):
 w=5;sub=3 if fmt==7 else 0;row=w*{0:2,1:3,2:4,7:2}.get(fmt,2);ss=row+sp;ds=row+dp;src=ss*(h-1)+row;dst=ds*(h-1)+row;sa=src if sub else 0;da=dst if sub else 0;ln=src+(w*h if sub else 0);size=dst+((w+ap)*(h-1)+w if sub else 0)
 img=pack('<7IHHBBB25x',0 if case==3 else X,ln-(case==5),123,0,0,ss if case!=7 else row-1,ln+1 if case==8 else sa-1 if case==9 and sa else sa,w,h,codec,fmt,sub)
 dst=pack('<5IHHBB10x',{4:0,10:X+1,11:X-1,12:X+ln,13:0xfffffff8}.get(case,Y),size-(case==6),ds if case!=14 else row-1,da-1 if case==15 and da else da,w+ap if ap else 0,w+(case==16),h+(case==17),fmt+(case==18),sub+(case==19))
 args=(img,dst,st,rc,mask,case-1 if case in (1,2) else -1)
 try:
  a=x.run(*args);b=y.run(*args)
 except UcError as ex:
  print('EXC',group,'fmt',fmt,'h',h,'sp',sp,'dp',dp,'ap',ap,'case',case,'st',st,'codec',codec,'rc',rc,'mask',mask,ex);raise SystemExit(1)
 tot[group]+=1;ok[group]+=a[0]==0
 if a!=b:
  if bad[group]<2:print('DIFF',group,fmt,h,sp,dp,ap,case,st,codec,rc,mask,a[:2],b[:2],[i for i in range(5) if a[i]!=b[i]])
  bad[group]+=1
for fmt,h,sp,dp,ap,case,st in product([0,1,2,7],[1,3],[0,4],[0,2],[0,3],range(20),[0,1,2]):
 if fmt!=7 and ap:continue
 test('raw'+str(fmt),fmt,h,sp,dp,ap,case,st)
for mask,codec,rc,st in product(range(4),list(range(11))+[255],[0,-6],[0,1,2]):test('dispatch',codec=codec,rc=rc,st=st,mask=mask)
print('tests',tot,sum(tot.values()),'successful return',ok,'mismatches',bad);assert not bad