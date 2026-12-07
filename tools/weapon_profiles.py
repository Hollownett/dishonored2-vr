"""Writes src/weapon_profile_data.hpp: per-weapon cross-section stations along the weapon's forward (+x) axis, measured from the
game's own player weapon meshes (read-only; reuses extract_arm_assets.py's container reader).
Frame: the model's own (x forward, y across, z up); the sword's tip lands at x = .65, the blade length the mod already uses, so the
model frame is the grip frame for the sword. Per 2 cm slab of the densified mesh surface: x, centre (y, z), half extents (hy, hz).
Also writes src/weapon_surface_data.hpp: the same meshes' SURFACE, one point per 1 cm cell (the cell's mean of the densified surface), the
weapon's real collision body for hand_contact (user 2026-12-05: "real weapons collision body, same as physical props contact").
Usage: python tools/weapon_profiles.py [--game DIR]   (run from the repo root or tools/)"""
import argparse,struct,sys
from pathlib import Path
import numpy as np
sys.path.insert(0,str(Path(__file__).resolve().parent))
from extract_arm_assets import index_entries,resource_path,exact,unpack_asset

WEAPONS={ # key: (resource, x0, x1) - x range kept (the sword's hilt behind the fist is the hand's)
    'sword':('generated/basemodel/models/weapons/sword_player/sword_player.bmd6model',0.0,9.0),
    'pistol':('generated/basemodel/models/weapons/gun_player/gun_player.bmd6model',-9.0,9.0),
    'crossbow':('generated/basemodel/models/weapons/crossbow/crossbow_corvo.bmd6model',-9.0,9.0)}
# v1645 (user: "don't forget the Outsider ... tweaks for sword"): Death of the Outsider's two player blade meshes, boxes only (the hand body's
# held shape; DOTO's legacy solid keeps its capsule). Its Voltaic Gun is worn on the forearm: no boxes in the hand.
DOTO={'doto_assassinsword':('generated/basemodel/models/weapons/dlc01/player/billie/assassinsword01/ply_billie_assassinsword01.bmd6model',0.0,9.0),
      'doto_knife':('generated/basemodel/models/weapons/dlc01/player/billie/knife01/ply_billie_knife01.bmd6model',0.0,9.0)}
NL=chr(10)
STATION=0.02
SURFACE_CELL=0.010
# 2026-12-06 (user, headset v1647: "weapon shapes are far from precise, especially with upgrades, and Death of the Outsider weapons"):
# every player weapon mesh in D2 and DOTO and every upgrade part mesh (equipmentupgrade.decl m_attachmentDef -> bmd6model, m_attachmentStaticModel
# -> bmodel). A part's vertices are in its own entity frame (tagged ones at their joint): the runtime poses each by the part entity's live frame
# (src/weapon_parts.hpp). The surface is a point cover: every 2 mm mesh sample within COVER_GAP of a ball (radius SURFACE_BALL), so the worst
# mesh-to-collider gap is <= 5 mm by construction and is MEASURED again by tests/weapon_hull_fit_check.cpp against the dumped samples.
SURFACE_BALL=0.004
COVER_GAP=0.0040
BOX_BUDGETS=(24,18,12,8)
BASES_EXTRA={ # more bases with stations (the contact kinds pistol / crossbow are Corvo's; Emily has her own meshes)
    'emily_pistol':('bmd6','generated/basemodel/models/weapons/gun_player/gun_emily.bmd6model',-9.0,9.0),
    'emily_crossbow':('bmd6','generated/basemodel/models/weapons/crossbow/crossbow_emily.bmd6model',-9.0,9.0),
    'guard_sword':('bmd6','generated/basemodel/models/weapons/sword_gs_elite/sword_gs_elite_player.bmd6model',0.0,9.0)}
DOTO_BASES={'doto_voltaic':('bmd6','generated/basemodel/models/weapons/dlc01/player/billie/gaussgun01/ply_billie_gaussgun01.bmd6model',-9.0,9.0)}
_G='generated/basemodel/models/weapons/'
PARTS={ # key (the part def / lwo file stem): (format, resource)
    **{k:('bmd6',_G+d+'/'+k+'.bmd6model') for k,d in (
        ('gun_player_accuracy_2','gun_player'),('gun_player_mag_regular_up','gun_player'),('gun_player_reload_speed_1','gun_player'),('gun_player_reload_speed_2','gun_player'),
        ('gun_emily_accuracy_lvl0','gun_player'),('gun_emily_accuracy_lvl2','gun_player'),('gun_emily_full_auto','gun_player'),('gun_emily_mag_01','gun_player'),
        ('gun_emily_mag_02','gun_player'),('gun_emily_mag_03','gun_player'),('gun_emily_reload_speed_lvl1','gun_player'),
        ('crossbow_corvo_range','crossbow'),('crossbow_corvo_firelock','crossbow'),('crossbow_corvo_nailgun','crossbow'),('crossbow_emily_railgun','crossbow'))},
    **{k:('bmodel','generated/model/models/weapons/'+d+'/'+k+'.bmodel') for k,d in (
        ('gun_player_accuracy_1','gun_player'),('gun_player_mag_regular','gun_player'),('gun_player_shotgun','gun_player'),('gun_player_snipe','gun_player'),
        ('gun_emily_accuracy_lvl1','gun_player'),('gun_emily_reload_speed_lvl2','gun_player'),('gun_emily_burst','gun_player'),
        ('crossbow_corvo_accuracy','crossbow'),('crossbow_corvo_reload_speed','crossbow'),('crossbow_emily_accuracy','crossbow'),('crossbow_emily_range','crossbow'),
        ('crossbow_emily_reload_speed','crossbow'),('crossbow_emily_snipe','crossbow'))}}

def mesh_bmodel(d):
    """1LMB static model (m_attachmentStaticModel .lwo): a run of BTRI blocks like MM6B's, no skeleton."""
    o=d.find(b'BTRI');pts=[];tris=[]
    while o>=0:
        o+=8;cpu=struct.unpack_from('<I',d,o)[0];o+=8+40;nv=struct.unpack_from('<I',d,o)[0];o+=12
        stride=32 if cpu==1 else 44 if cpu==10 else 36
        p=np.frombuffer(d,np.uint8,nv*stride,o).reshape(nv,stride)[:,:12].copy().view('<f4').reshape(nv,3).astype(np.float64);o+=nv*stride
        ni=struct.unpack_from('<I',d,o)[0];o+=4;ix=np.frombuffer(d,'<u2',ni,o).astype(np.int64);o+=ni*2+24+4
        nr=struct.unpack_from('<I',d,o)[0];o+=4+nr*12+48
        base=sum(len(q) for q in pts);pts.append(p);tris.append((ix[:ni//3*3]+base).reshape(-1,3));o=d.find(b'BTRI',o)
    return np.vstack(pts),np.vstack(tris)

def load_assets(root,names):
    """name -> unpacked bytes, scanning every base/*.index (the patch index last: it overrides)."""
    out={};names={n.lower() for n in names}
    for ip in sorted(Path(root,'base').glob('game*.index')):
        c=ip.name.split('_')[0].split('.')[0]
        with ip.open('rb') as s:
            for e in index_entries(s):
                n=e['destination'].replace(chr(92),'/').lower()
                if n in names and e['size']:
                    with resource_path(Path(root,'base'),c,e['resource_id']).open('rb') as f:
                        exact(f,4);f.seek(e['offset']);out[n]=unpack_asset(exact(f,e['packed']),e['size'])
    return out

def upgrade_map(root):
    """upgrade decl stem -> (static part key, def part key): from every equipmentupgrade decl (m_attachmentStaticModel .lwo / m_attachmentDef .def)."""
    import re
    out={}
    for ip in sorted(Path(root,'base').glob('game*.index')):
        c=ip.name.split('_')[0].split('.')[0]
        with ip.open('rb') as s:
            for e in index_entries(s):
                n=e['destination'].replace(chr(92),'/').lower()
                if n.endswith('.equipmentupgrade.decl') and e['size']:
                    with resource_path(Path(root,'base'),c,e['resource_id']).open('rb') as f:
                        exact(f,4);f.seek(e['offset']);d=unpack_asset(exact(f,e['packed']),e['size']).decode('latin1')
                    st=re.search(r'm_attachmentStaticModel = "[^"]*?([^/"]+)\.lwo"',d);df=re.search(r'm_attachmentDef = "[^"]*?([^/"]+)\.def"',d)
                    out[n.rsplit('/',1)[1][:-len('.equipmentupgrade.decl')]]=(st.group(1) if st else '',df.group(1) if df else '')
    return out

def load_mesh(root,fmt,res):
    d=load_assets(root,[res]).get(res.lower())
    if d is None: raise SystemExit('missing '+res)
    return mesh_bmodel(d) if fmt=='bmodel' else mesh(d)

def samples(p,t,step):
    """Mesh surface samples (the corners + a barycentric lattice per triangle, spacing <= step)."""
    return densify(p,t,step)

def cover_surface(S):
    """The collider's ball centres: a subset of the mesh samples such that every sample lies within SURFACE_BALL+COVER_GAP of a centre
    (so the union of balls has no mesh point more than COVER_GAP outside it). Seeded by the sample nearest each 1 cm cell's mean (the old
    surface), then topped up greedily over the uncovered samples (cells of the cover radius)."""
    from scipy.spatial import cKDTree
    reach=SURFACE_BALL+COVER_GAP
    key=np.floor(S/SURFACE_CELL).astype(np.int64);_,inv=np.unique(key,axis=0,return_inverse=True);inv=inv.reshape(-1)
    cnt=np.bincount(inv);mean=np.stack([np.bincount(inv,S[:,k])/cnt for k in range(3)],1)
    d=np.linalg.norm(S-mean[inv],axis=1);order=np.lexsort((d,inv));first=np.r_[True,inv[order][1:]!=inv[order][:-1]]
    C=S[order[first]]
    for _ in range(12):
        dist,_i=cKDTree(C).query(S);bad=S[dist>reach]
        if not len(bad): break
        _,k=np.unique(np.floor(bad/(reach*.8)).astype(np.int64),axis=0,return_index=True);C=np.vstack([C,bad[k]])
    dist,_i=cKDTree(C).query(S)
    return C[np.lexsort((C[:,2],C[:,1],C[:,0]))],float(max(dist.max()-SURFACE_BALL,0.))

def box_gap(P,boxes,S):
    """Worst distance from a mesh sample to its nearest box (0 inside) and the worst overshoot: a box-surface lattice point's distance to the mesh."""
    from scipy.spatial import cKDTree
    c=np.array([b[0] for b in boxes]);h=np.array([b[1] for b in boxes]);tree=cKDTree(S)
    miss=0.
    for lo in range(0,len(S),200000):
        q=S[lo:lo+200000];dd=np.full(len(q),1e9)
        for ci,hi in zip(c,h):
            e=np.maximum(np.abs(q-ci)-hi,0);dd=np.minimum(dd,np.linalg.norm(e,axis=1))
        miss=max(miss,dd.max())
    over=0.
    for ci,hi in zip(c,h):
        g=[np.linspace(-1,1,max(2,int(2*h_/.006)+1))*h_ for h_ in hi];X,Y,Z=np.meshgrid(*g,indexing='ij')
        face=np.zeros(X.shape,bool);face[0]=face[-1]=True;face[:,0]=face[:,-1]=True;face[:,:,0]=face[:,:,-1]=True
        q=np.stack([X[face],Y[face],Z[face]],1)+ci;over=max(over,tree.query(q)[0].max())
    return float(miss),float(over)

def mesh(d):
    """MM6B: header, skeleton name, bounds, surfaces (BTRI blocks: cpu 9 = 28-byte vertices, planar f32x3 positions first, u16 triangle list)."""
    o=4
    def u32():
        nonlocal o
        v=struct.unpack_from('<I',d,o)[0];o+=4;return v
    sl=u32();o+=sl;o+=26 if sl else 24
    pts=[];tris=[]
    for si in range(u32()):
        if si==0:
            l=u32();o+=l;l=u32();o+=l;u32();o+=5
        else:
            o=d.find(b'BTRI',o)
            if o<0: break
        assert d[o:o+4]==b'BTRI';o+=4
        u32();cpu,_gpu=u32(),u32();o+=40;nv=u32();o+=8
        stride=32 if cpu==1 else 44 if cpu==10 else 36
        raw=np.frombuffer(d,np.uint8,nv*stride,o)
        p=(raw[:nv*12].view('<f4').reshape(nv,3) if stride!=32 else raw.reshape(nv,32)[:,:12].copy().view('<f4').reshape(nv,3)).astype(np.float64)
        o+=nv*stride;ni=u32();ix=np.frombuffer(d,'<u2',ni,o).astype(np.int64);o+=ni*2+24;u32();nr=u32();o+=nr*12+48
        base=sum(len(q) for q in pts);pts.append(p);tris.append((ix[:ni//3*3]+base).reshape(-1,3))
    return np.vstack(pts),np.vstack(tris)

def densify(p,t,step=0.004):
    out=[p]
    for a,b,c in p[t]:
        n=int(np.ceil(max(np.linalg.norm(b-a),np.linalg.norm(c-b),np.linalg.norm(a-c))/step))
        if n<2: continue
        i,j=np.meshgrid(np.arange(n+1),np.arange(n+1));k=i+j<=n;u=(i[k]/n)[:,None];v=(j[k]/n)[:,None]
        out.append(a+(b-a)*u+(c-a)*v)
    return np.vstack(out)

def stations(P,x0,x1):
    rows=[]
    for x in np.arange(np.floor(max(P[:,0].min(),x0)/STATION)*STATION,min(P[:,0].max(),x1),STATION):
        q=P[(P[:,0]>=x)&(P[:,0]<x+STATION)]
        if len(q)<3: continue
        y0,y1,z0,z1=q[:,1].min(),q[:,1].max(),q[:,2].min(),q[:,2].max()
        rows.append((x+STATION/2,(y0+y1)/2,(z0+z1)/2,(y1-y0)/2,(z1-z0)/2))
    return rows

def stations_along(P,x0,x1):
    """v1650: the same cross-section stations along the mesh's LONGEST axis a (the Voltaic gun runs along y): {along, centre of axis a+1, centre of a+2, half a+1, half a+2}.
    Only the bead chain (weapon_profile.hpp) reads them; the x stations stay the slab boxes' (a slab across a y-long gun is right)."""
    a=int(np.argmax(P.max(0)-P.min(0)))
    if a==0: return 0,stations(P,x0,x1)
    Q=np.stack([P[:,a],P[:,(a+1)%3],P[:,(a+2)%3]],1)
    return a,stations(Q,-1e9,1e9)

BOXES=24   # hand_compound.hpp: 32 children, 7 for the hand (v1645 user: "much more precise" shapes; crossbow worst gap 63 -> 29 mm)
def fit_boxes(P,k,snaps=()):
    """v1645 (user, headset v1644: gun and crossbow shapes "more aligned with the actual visual"): k boxes in the model frame, greedy:
    split the box whose best axis-aligned cut (over the sorted surface points) removes the most volume, until k. Every surface point stays
    inside a box. The crossbow's thin bow arms part from its stock (2 cm stations made them one 34 x 10 cm plate: 9603 -> 3548 cm3)."""
    vol=lambda lo,hi: np.prod(np.maximum(hi-lo,.008),axis=-1)
    _,keep=np.unique(np.floor(P/.003).astype(np.int64),axis=0,return_index=True);P=P[keep]   # thinned: the greedy sort is the cost
    boxes=[P];snap={}
    fin=lambda bs:[((Q.min(0)+Q.max(0))/2,np.maximum((Q.max(0)-Q.min(0))/2,.002)) for Q in bs]
    while len(boxes)<k:
        if len(boxes) in snaps: snap[len(boxes)]=fin(boxes)
        best=None
        for bi,Q in enumerate(boxes):
            if len(Q)<8: continue
            v0=vol(Q.min(0),Q.max(0))
            for ax in range(3):
                S=Q[np.argsort(Q[:,ax],kind='stable')]
                lo,hi=np.minimum.accumulate(S),np.maximum.accumulate(S)
                rlo,rhi=np.minimum.accumulate(S[::-1])[::-1],np.maximum.accumulate(S[::-1])[::-1]
                tot=vol(lo[:-1],hi[:-1])+vol(rlo[1:],rhi[1:]);i=int(np.argmin(tot))
                if best is None or v0-tot[i]>best[0]: best=(v0-tot[i],bi,S[:i+1],S[i+1:])
        if best is None or best[0]<=0: break
        boxes[best[1]:best[1]+1]=[best[2],best[3]]
    return (fin(boxes),snap) if snaps else fin(boxes)

TIGHT_VOXEL=0.003
def tight_boxes(P,v=TIGHT_VOXEL):
    """v1649 tight boxes: the mesh voxelised at v (4 mm), enclosed cavities filled (a solid), then merged into axis boxes (z runs, then equal runs
    across y, then across x). Every mesh sample lies inside a box (miss 0); a box face is at most one voxel off the surface. Returns (boxes, filled, lo)."""
    from scipy.ndimage import binary_fill_holes,binary_closing
    lo=P.min(0)-2*v;idx=np.floor((P-lo)/v).astype(np.int64);dims=idx.max(0)+3
    occ=np.zeros(dims,bool);occ[idx[:,0],idx[:,1],idx[:,2]]=True
    occ=binary_closing(occ,iterations=1);filled=binary_fill_holes(occ)|occ
    # carve: a surface voxel whose centre is farther than its half diagonal from every sample holds no sample, so it only adds overshoot
    from scipy.ndimage import binary_erosion
    from scipy.spatial import cKDTree
    tree=cKDTree(P);rim=np.argwhere(filled&~binary_erosion(filled))
    far=tree.query(lo+(rim+.5)*v)[0]>v*0.72
    filled=filled.copy();filled[tuple(rim[far].T)]=False
    runs={}   # (x,y) -> [(z0,z1)]
    xs,ys=np.nonzero(filled.any(2))
    for x,y in zip(xs,ys):
        col=np.r_[False,filled[x,y],False];d=np.diff(col.astype(np.int8));z0=np.nonzero(d==1)[0];z1=np.nonzero(d==-1)[0]
        runs[(x,y)]=list(zip(z0,z1))
    # across y: same (x,z0,z1) on consecutive y
    strips={}   # (x,z0,z1) -> [(y0,y1)]
    for (x,y),rs in sorted(runs.items()):
        for z0,z1 in rs:
            lst=strips.setdefault((x,z0,z1),[])
            if lst and lst[-1][1]==y: lst[-1]=(lst[-1][0],y+1)
            else: lst.append((y,y+1))
    # across x: same (y0,y1,z0,z1) on consecutive x
    slabs={}
    for (x,z0,z1),ys_ in sorted(strips.items()):
        for y0,y1 in ys_:
            lst=slabs.setdefault((y0,y1,z0,z1),[])
            if lst and lst[-1][1]==x: lst[-1]=(lst[-1][0],x+1)
            else: lst.append((x,x+1))
    out=[]
    for (y0,y1,z0,z1),xr in slabs.items():
        for x0,x1 in xr:
            a=lo+np.array([x0,y0,z0])*v;b=lo+np.array([x1,y1,z1])*v;out.append(((a+b)/2,(b-a)/2))
    out.sort(key=lambda t:(round(t[0][0],4),round(t[0][1],4),round(t[0][2],4)))
    return out,filled,lo

def tight_overshoot(filled,lo,S,v=TIGHT_VOXEL):
    """Worst distance from the union's boundary (exposed voxel faces' centres) to the nearest mesh sample."""
    from scipy.spatial import cKDTree
    tree=cKDTree(S);worst=0.
    for ax in range(3):
        for sg in (-1,1):
            nb=np.roll(filled,sg,axis=ax);nb_empty=~nb
            idx=np.argwhere(filled&nb_empty)
            if not len(idx): continue
            c=lo+(idx+.5)*v;c[:,ax]+=sg*(-v/2)   # the face towards the empty neighbour (roll by +1 looks at index-1)
            worst=max(worst,tree.query(c)[0].max())
    return float(worst)

def fmt_boxes(name,boxes):
    return [f'inline constexpr Box {name}[]={{']+[f'    {{{c[0]:.4f}f,{c[1]:.4f}f,{c[2]:.4f}f,{h[0]:.4f}f,{h[1]:.4f}f,{h[2]:.4f}f}},' for c,h in boxes]+['};']
def fmt_points(name,Q,prec=4):
    return [f'inline constexpr float {name}[][3]={{']+[f'    {{{q[0]:.{prec}f}f,{q[1]:.{prec}f}f,{q[2]:.{prec}f}f}},' for q in Q]+['};']

def main():
    ap=argparse.ArgumentParser();ap.add_argument('--game',type=Path,default=Path(r'C:\Program Files (x86)\Steam\steamapps\common\Dishonored2'))
    ap.add_argument('--doto',type=Path,default=Path(r'C:\Program Files (x86)\Steam\steamapps\common\Dishonored_DeathOfTheOutsider'))
    ap.add_argument('--src',type=Path,default=Path(__file__).resolve().parents[1]/'src')
    ap.add_argument('--lab',type=Path,default=Path(__file__).resolve().parents[1]/'artifacts'/'weapon-lab');a=ap.parse_args()
    a.lab.mkdir(parents=True,exist_ok=True)
    # key -> (game dir, format, resource, x0, x1, stations?)
    srcs={k:(a.game,'bmd6',r,x0,x1) for k,(r,x0,x1) in WEAPONS.items()}
    srcs.update({k:(a.game,f,r,x0,x1) for k,(f,r,x0,x1) in BASES_EXTRA.items()})
    srcs.update({k:(a.doto,'bmd6',r,x0,x1) for k,(r,x0,x1) in DOTO.items()})
    srcs.update({k:(a.doto,f,r,x0,x1) for k,(f,r,x0,x1) in DOTO_BASES.items()})
    prof=['#pragma once','// GENERATED by tools/weapon_profiles.py: cross-sections of the game player weapon meshes along +x, 2 cm stations.',
           '// {x, centre y, centre z, half y, half z} in the model frame (x forward, z up), metres.','#include <cstddef>','namespace d2vr::weapon_profile_data {','struct Station {float x,y,z,hy,hz;};',
           'struct Box {float cx,cy,cz,hx,hy,hz;};   // fit_boxes: centre, half extents (model frame); <key>_boxes is the 24-box set, _boxes18/_boxes12/_boxes8 smaller budgets (a held part takes the difference)']
    surf=['#pragma once','// GENERATED by tools/weapon_profiles.py: the game player weapon mesh SURFACES as ball centres (a subset of the mesh samples: every 3 mm',
          '// mesh sample within 8 mm of a centre, balls of weapon_surface_radius 4 mm: worst mesh-to-collider gap <= 4 mm (4.5 with the 1 mm print rounding)), model frame (x forward, z up), metres.',
          'namespace d2vr::weapon_surface_data {']
    report=[];tight=[]
    for key,(root,fmt,res,x0,x1) in srcs.items():
        p,t=load_mesh(root,fmt,res);P=samples(p,t,.003);P=P[(P[:,0]>=x0)&(P[:,0]<=x1)]
        np.asarray(P,np.float32).tofile(a.lab/(key+'.f32'))
        rows=stations(densify(p,t),x0,x1)
        D=densify(p,t);D=D[(D[:,0]>=x0)&(D[:,0]<=x1)];axis,arows=stations_along(D,x0,x1)
        C,gap=cover_surface(P)
        full,boxes=fit_boxes(P,24,BOX_BUDGETS);boxes[24]=full
        miss,over=box_gap(P,boxes[24],P[::max(1,len(P)//400000)])
        prof.append(f'inline constexpr Station {key}[]={{')
        prof+=[f'    {{{r[0]:.4f}f,{r[1]:.4f}f,{r[2]:.4f}f,{r[3]:.4f}f,{r[4]:.4f}f}},' for r in rows];prof.append('};')
        prof.append(f'inline constexpr unsigned {key}_ax_id={axis};inline constexpr Station {key}_ax[]={{')
        prof+=[f'    {{{r[0]:.4f}f,{r[1]:.4f}f,{r[2]:.4f}f,{r[3]:.4f}f,{r[4]:.4f}f}},' for r in arows];prof.append('};')
        for n in BOX_BUDGETS: prof+=fmt_boxes(key+('_boxes' if n==24 else f'_boxes{n}'),boxes[n])
        surf+=fmt_points(key,C)
        tb,tf,tlo=tight_boxes(P);tight.append((key,tb));tover=tight_overshoot(tf,tlo,P);print('   tight boxes %5d overshoot %.2f mm'%(len(tb),tover*1000))
        report.append((key,len(P),len(C),gap*1000,miss*1000,over*1000));print('%-24s samples %7d balls %5d  ball gap %.2f mm  box miss %.2f over %.1f mm'%report[-1])
    prof.append('}');(a.src/'weapon_profile_data.hpp').write_text(NL.join(prof)+NL,encoding='utf-8',newline=NL)
    surf.append('}');(a.src/'weapon_surface_data.hpp').write_text(NL.join(surf)+NL,encoding='utf-8',newline=NL)
    # the upgrade parts: surface + <= 3 boxes each + the mesh bounds, one table
    pr=['#pragma once','// GENERATED by tools/weapon_profiles.py: every player weapon UPGRADE part mesh (equipmentupgrade.decl m_attachmentDef / m_attachmentStaticModel).',
        '// Vertices are in the part entity own frame (a tagged part, e.g. the pistol magazine socket or the crossbow cross_rot_jnt, sits at its joint):',
        '// src/weapon_parts.hpp poses each by the live part entity frame. Surface = ball centres as weapon_surface_data.hpp; boxes = a coarse fit (hand compound).',
        '#include "weapon_profile_data.hpp"','namespace d2vr::weapon_part_data {']
    table=[]
    for key,(fmt,res) in PARTS.items():
        p,t=load_mesh(a.game,fmt,res);P=samples(p,t,.003);np.asarray(P,np.float32).tofile(a.lab/(key+'.f32'))
        tb,tf,tlo=tight_boxes(P);tight.append((key,tb));tover=tight_overshoot(tf,tlo,P);print('   tight boxes %5d overshoot %.2f mm'%(len(tb),tover*1000))
        C,gap=cover_surface(P);bx=fit_boxes(P,3);miss,over=box_gap(P,bx,P[::max(1,len(P)//400000)])
        pr+=fmt_points('s_'+key,C,3)+[l.replace('inline constexpr Box','inline constexpr weapon_profile_data::Box').replace(f'{key}[]',f'b_{key}[]') for l in fmt_boxes(key,bx)]
        table.append((key,len(C),len(bx),P.min(0),P.max(0)))
        report.append((key,len(P),len(C),gap*1000,miss*1000,over*1000));print('%-24s samples %7d balls %5d  ball gap %.2f mm  box miss %.2f over %.1f mm'%report[-1])
    pr.append('struct Part {const char* name;const float (*surface)[3];unsigned surface_n;const weapon_profile_data::Box* box;unsigned box_n;float lo[3],hi[3];};')
    pr.append('inline constexpr Part parts[]={')
    for key,n,nb,lo,hi in table:
        pr.append(f'    {{"{key}",s_{key},{n},b_{key},{nb},{{{lo[0]:.4f}f,{lo[1]:.4f}f,{lo[2]:.4f}f}},{{{hi[0]:.4f}f,{hi[1]:.4f}f,{hi[2]:.4f}f}}}},')
    pr.append('};')
    pr.append('// the player weapon upgrade decl (its own name, last path segment, lower case) -> the part keys it spawns: static part model (slot 0), part def (slot 1)')
    pr.append('struct UpgradeMap {const char* upgrade;const char* statik;const char* def;};')
    pr.append('inline constexpr UpgradeMap upgrade_map[]={')
    um=upgrade_map(a.game);um.update(upgrade_map(a.doto))
    for k,(st,df) in sorted(um.items()):
        if st in PARTS or df in PARTS:
            pr.append('    {"%s","%s","%s"},'%(k,st if st in PARTS else '',df if df in PARTS else ''))
    pr.append('};')
    pr.append('}')
    (a.src/'weapon_part_data.hpp').write_text(NL.join(pr)+NL,encoding='utf-8',newline=NL)
    tl=['#pragma once','// GENERATED by tools/weapon_profiles.py: TIGHT boxes per weapon / part mesh (the mesh voxelised at 3 mm, cavities filled, merged into axis boxes in the',
        '// mesh frame): every mesh sample is inside a box, a box face is <= 6 mm off the mesh surface. Counts are in the hundreds to ~2000 (the hand compound cache is 1024).',
        '#include "weapon_profile_data.hpp"','namespace d2vr::weapon_box_data {']
    for key,tb in tight:
        tl.append('inline constexpr weapon_profile_data::Box t_%s[]={'%key)
        tl+=['    {%.4ff,%.4ff,%.4ff,%.4ff,%.4ff,%.4ff},'%(c[0],c[1],c[2],h[0],h[1],h[2]) for c,h in tb];tl.append('};')
    tl.append('struct Tight {const char* name;const weapon_profile_data::Box* box;unsigned n;};')
    tl.append('inline constexpr Tight tight[]={')
    tl+=['    {"%s",t_%s,%d},'%(k,k,len(tb)) for k,tb in tight];tl.append('};')
    tl.append('inline constexpr unsigned tight_max=%d;'%max(len(tb) for _,tb in tight));tl.append('}')
    (a.src/'weapon_box_data.hpp').write_text(NL.join(tl)+NL,encoding='utf-8',newline=NL)
    print('tight boxes: max per mesh',max(len(tb) for _,tb in tight),'total',sum(len(tb) for _,tb in tight))
    (a.lab/'report.csv').write_text('key,samples,balls,ball_gap_mm,box_miss_mm,box_over_mm'+NL+NL.join('%s,%d,%d,%.3f,%.3f,%.3f'%r for r in report)+NL)
    print('worst ball gap %.2f mm'%max(r[3] for r in report))
if __name__=='__main__': main()
