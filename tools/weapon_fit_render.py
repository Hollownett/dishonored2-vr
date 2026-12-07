"""Offline renderer for the weapon colliders (2026-12-06): overlays each weapon / upgrade-part MESH (grey, the 3 mm lattice samples tools/weapon_profiles.py
dumped to artifacts/weapon-lab/<key>.f32) with its COLLIDER (the compiled-in ball set read back out of src/weapon_surface_data.hpp / weapon_part_data.hpp, red
circles at the real 4 mm radius) and fitted boxes (blue), in three orthographic views (side x-z, top x-y, front y-z), plus the worst-gap sample
highlighted. Also composed sheets: a base weapon with its untagged upgrade parts at identity.
Usage: python tools/weapon_fit_render.py [outdir]   (default artifacts/weapon-fit; reads the headers, so run after tools/weapon_profiles.py)"""
import re,sys
from pathlib import Path
import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.collections import PatchCollection
from matplotlib.patches import Circle,Rectangle
from scipy.spatial import cKDTree

ROOT=Path(__file__).resolve().parents[1];LAB=ROOT/'artifacts'/'weapon-lab'
BALL=0.004
def read_points(text,prefix=''):
    out={}
    for m in re.finditer(r'inline constexpr float (\w+)\[\]\[3\]=\{(.*?)\};',text,re.S):
        name=m.group(1)
        if prefix and not name.startswith(prefix): continue
        out[name[len(prefix):]]=np.array(re.findall(r'\{(-?[\d.]+)f,(-?[\d.]+)f,(-?[\d.]+)f\}',m.group(2)),dtype=float)
    return out
def read_boxes(text):
    out={}
    for m in re.finditer(r'inline constexpr (?:weapon_profile_data::)?Box (\w+)\[\]=\{(.*?)\};',text,re.S):
        out[m.group(1)]=np.array(re.findall(r'\{(-?[\d.]+)f,(-?[\d.]+)f,(-?[\d.]+)f,(-?[\d.]+)f,(-?[\d.]+)f,(-?[\d.]+)f\}',m.group(2)),dtype=float)
    return out
VIEWS=(('side x-z',0,2),('top x-y',0,1),('front y-z',1,2))
def draw(ax,mesh,balls,boxes,a,b,title,worst=None):
    ax.scatter(mesh[::max(1,len(mesh)//30000),a],mesh[::max(1,len(mesh)//30000),b],s=.2,c='#999999',linewidths=0)
    ax.add_collection(PatchCollection([Circle((p[a],p[b]),BALL) for p in balls],facecolor='none',edgecolor='#d02020',linewidths=.25))
    for bx in boxes: ax.add_patch(Rectangle((bx[a]-bx[3+a],bx[b]-bx[3+b]),2*bx[3+a],2*bx[3+b],fill=False,edgecolor='#2060d0',linewidth=.2))
    if worst is not None: ax.plot([worst[a]],[worst[b]],'o',mfc='none',mec='#00a000',ms=7)
    ax.set_aspect('equal');ax.autoscale();ax.set_title(title,fontsize=8);ax.tick_params(labelsize=6)
def render(key,mesh,balls,boxes,outdir):
    d,_i=cKDTree(balls).query(mesh);worst=mesh[int(np.argmax(d))]
    fig,axes=plt.subplots(1,3,figsize=(15,4.2),dpi=110)
    for ax,(name,a,b) in zip(axes,VIEWS): draw(ax,mesh,balls,boxes,a,b,f'{key}  {name}',worst)
    fig.suptitle(f'{key}: {len(mesh)} mesh samples, {len(balls)} balls (r 4 mm), {len(boxes)} boxes; worst mesh-to-collider gap {max(d.max()-BALL,0)*1000:.2f} mm (green ring)',fontsize=9)
    fig.tight_layout();fig.savefig(outdir/f'{key}.png');plt.close(fig)
    return max(d.max()-BALL,0)
def main():
    out=Path(sys.argv[1]) if len(sys.argv)>1 else ROOT/'artifacts'/'weapon-fit';out.mkdir(parents=True,exist_ok=True)
    surf=read_points((ROOT/'src'/'weapon_surface_data.hpp').read_text(encoding='utf-8'))
    ptxt=(ROOT/'src'/'weapon_part_data.hpp').read_text(encoding='utf-8');parts=read_points(ptxt,'s_')
    tight=read_boxes((ROOT/'src'/'weapon_box_data.hpp').read_text(encoding='utf-8'))   # v1649: the tight boxes
    worst=0;rows=[]
    for key,balls in {**surf,**parts}.items():
        f=LAB/(key+'.f32')
        if not f.exists(): print('no samples for',key);continue
        mesh=np.fromfile(f,np.float32).reshape(-1,3).astype(float)
        boxes=tight.get('t_'+key,np.zeros((0,6)))
        g=render(key,mesh,balls,boxes,out);worst=max(worst,g);rows.append((key,g));print('%-30s worst gap %.2f mm'%(key,g*1000))
    # composed: the base with its parts at identity (the untagged ones; a tagged part needs its live joint frame)
    for base,keys in (('pistol',['gun_player_accuracy_1','gun_player_accuracy_2','gun_player_mag_regular_up','gun_player_reload_speed_2','gun_player_snipe']),
                      ('emily_pistol',['gun_emily_accuracy_lvl1','gun_emily_accuracy_lvl2','gun_emily_mag_03','gun_emily_full_auto']),
                      ('crossbow',['crossbow_corvo_range','crossbow_corvo_firelock','crossbow_corvo_nailgun']),
                      ('emily_crossbow',['crossbow_emily_railgun'])):
        if base not in surf: continue
        meshes=[np.fromfile(LAB/(k+'.f32'),np.float32).reshape(-1,3).astype(float) for k in [base]+keys if (LAB/(k+'.f32')).exists()]
        balls=np.vstack([surf[base]]+[parts[k] for k in keys if k in parts]);mesh=np.vstack(meshes)
        render(base+'__composed',mesh,balls,np.vstack([tight['t_'+base]]+[tight['t_'+k] for k in keys if 't_'+k in tight]),out)
    (out/'report.txt').write_text('\n'.join('%s %.3f mm'%(k,g*1000) for k,g in rows)+'\nworst %.3f mm\n'%(worst*1000))
    print('worst %.2f mm; images in %s'%(worst*1000,out))
main()
