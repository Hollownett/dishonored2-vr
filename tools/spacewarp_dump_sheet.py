"""Sheet of SW2_DUMP lab dumps (spacewarp_v2_check.exe): per case  truth | source | v2 BEFORE | v2 AFTER | class error map, 4x zoom.
Colour in the lab encodes (box-local x, y, id in B). Shown: id class (wall grey, body blue, hand orange) shaded by a local-coordinate checker;
error map: red = body px showing wall, yellow = wall px showing body, magenta = other class mismatch.
usage: spacewarp_dump_sheet.py OUT.png TAG_SUBSTR DIR_BEFORE [DIR_AFTER]  (N=96)"""
import sys,glob,os
import numpy as np
from PIL import Image,ImageDraw
N=96
def load(p): return np.fromfile(p,dtype=np.float32).reshape(N,N,4)
def cls(a):
    b=a[...,2]; return np.where(b<15,0,np.where(b<45,1,2))
def show(a):
    c=cls(a); chk=(((np.floor(a[...,0]*40)+np.floor(a[...,1]*40))%2)*.25+.6)
    base=np.array([[.55,.55,.55],[.25,.45,.95],[.95,.6,.2]])[c]
    return (base*chk[...,None]*255).clip(0,255).astype(np.uint8)
def errmap(o,t):
    co,ct=cls(o),cls(t); e=np.zeros((N,N,3),np.uint8)+40
    e[(ct==1)&(co==0)]=(255,0,0); e[(ct==0)&(co==1)]=(255,255,0)
    m=(co!=ct)&~(((ct==1)&(co==0))|((ct==0)&(co==1))); e[m]=(255,0,255)
    return e
def main():
    out,sub,db=sys.argv[1:4]; da=sys.argv[4] if len(sys.argv)>4 else None
    rows=[]
    for f in sorted(glob.glob(os.path.join(db,'hands_*%s*_truth.f32'%sub))):
        tag=os.path.basename(f)[:-len('_truth.f32')]
        t=load(f); s=load(f.replace('_truth','_source')); b=load(f.replace('_truth','_v2'))
        cols=[show(t),show(s),show(b),errmap(b,t)]
        if da and os.path.exists(os.path.join(da,tag+'_v2.f32')):
            a=load(os.path.join(da,tag+'_v2.f32')); cols+= [show(a),errmap(a,t)]
        im=Image.fromarray(np.concatenate(cols,1)).resize((N*len(cols)*3,N*3),Image.NEAREST)
        d=ImageDraw.Draw(im); d.text((2,2),tag.replace('hands_','')+'  truth|source|BEFORE|err'+('|AFTER|err' if da else ''),fill=(255,255,255)); rows.append(np.array(im))
    Image.fromarray(np.concatenate(rows,0)).save(out); print(out,len(rows))
main()
