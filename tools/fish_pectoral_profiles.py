"""Shared per-species data for the small independently animated fins."""
import numpy as np
from PIL import Image

# ID: root x/y within opaque side bounds, blade length and half span in
# 2x width/height units (fractions), trailing drop in blade lengths,
# fin-tip RGB, base opacity, static painted-fin cover strength.
PROFILES = {
    2:  (.71,.57,.115,.066,.26,(132,188,209),144,.52),  # neon tetra
    3:  (.67,.51,.160,.053,.35,(165,157,128),162,.64),
    4:  (.74,.50,.155,.073,.29,(104,163,153),172,.65),
    5:  (.73,.61,.230,.105,.46,(223,216,183),188,.77),
    6:  (.72,.55,.127,.084,.30,(153,165,193),140,.42),
    7:  (.69,.65,.170,.088,.43,(219,196,154),176,.65),
    9:  (.75,.57,.160,.080,.30,(57,121,213),183,.67),
    10: (.73,.58,.160,.090,.38,(216,194,58),176,.72),
    11: (.71,.59,.165,.083,.38,(215,174,108),168,.67),
    12: (.73,.58,.135,.095,.35,(208,181,106),160,.54),
    13: (.73,.60,.140,.090,.31,(188,189,170),162,.55),
    40: (.72,.58,.170,.090,.29,(112,135,188),180,.67),
    41: (.72,.59,.143,.092,.34,(185,98,177),159,.55),
    42: (.77,.63,.138,.087,.35,(192,141,147),150,.54),
    43: (.69,.62,.160,.108,.38,(207,87,42),180,.62),
}


def components(image, asset_id):
    """Return restored side texture, moving blade, anchors and swim cadence."""
    fx,fy,length_frac,span_frac,drop,tip,opacity,cover=PROFILES[asset_id]
    rgba=np.asarray(image.convert("RGBA"))
    h,w=rgba.shape[:2]
    yy,xx=np.mgrid[:h,:w]
    iy,ix=np.where(rgba[:,:,3]>=120)
    x0,x1=ix.min(),ix.max()
    y0,y1=iy.min(),iy.max()
    rx=x0+fx*(x1-x0); ry=y0+fy*(y1-y0)
    length=max(6,w*length_frac)
    span=max(1.5,h*span_frac)
    origin=np.array(tip,dtype=float)
    # Local restoration follows the color of each column, preserving stripes.
    # The matte only covers the overlapping painted fin, never the silhouette.
    u=(rx-xx)/length*1.10
    v=(yy-ry-drop*length*np.clip(u,0,1))/(span*1.22)
    patch=np.clip((1.18-((u-.48)/.63)**2-v*v)*1.72,0,1)
    yy_top=np.clip(np.rint(yy-2.05*span).astype(int),0,h-1)
    yy_bottom=np.clip(np.rint(yy+2.05*span).astype(int),0,h-1)
    a=rgba[yy_top,xx].astype(float)
    b=rgba[yy_bottom,xx].astype(float)
    wt=(a[:,:,3]>=185)*.66
    wb=(b[:,:,3]>=185)*.34
    patch*=cover*(rgba[:,:,3]>=220)*np.clip((wt+wb)*2,0,1)
    fill=(a[:,:,:3]*wt[:,:,None]+b[:,:,:3]*wb[:,:,None])/np.maximum(.01,(wt+wb)[:,:,None])
    base=rgba.copy()
    base[:,:,:3]=np.clip(np.rint(rgba[:,:,:3]*(1-patch[:,:,None])+fill*patch[:,:,None]),0,255).astype(np.uint8)

    fw=int(np.ceil(length))+4
    fh=int(np.ceil(span*2+drop*length))+4
    px=fw-2.0
    py=max(1.45,span*.62)
    ss=6
    gy,gx=np.mgrid[:fh*ss,:fw*ss]
    gx=(gx+.5)/ss-.5
    gy=(gy+.5)/ss-.5
    t=(px-gx)/length
    ut=np.clip(t,0,1)
    mid=py+drop*length*ut
    blade_span=.33+span*(.44+.49*ut)*np.sin(np.pi*ut)**.58
    q=(gy-mid)/blade_span
    keep=(t>=-.06)&(t<=1.05)&(abs(q)<=1)
    # A warmer root and tinted, translucent fin rays instead of a flat patch.
    body_sample=np.median(rgba[np.clip(np.arange(int(ry)-1,int(ry)+2),0,h-1),
                                   np.clip(int(rx+1),0,w-1),:3],axis=0)
    color=body_sample*.41+origin*.59
    ratio=(.32+.46*ut)[:,:,None]
    colored=color*(1-ratio)+origin*ratio
    ray=.89+.105*np.cos(17*np.arctan2(gy-py,px-gx+.2))
    colored*=ray[:,:,None]
    colored[(abs(q)>.83)&keep]*=.75
    alpha=np.where(keep,opacity*(.95-.30*ut),0)
    fin=Image.fromarray(np.dstack((np.clip(colored,0,255),alpha)).astype(np.uint8),"RGBA")
    fin=fin.resize((fw,fh),Image.Resampling.LANCZOS)
    # Longer fins use a slower stroke. Keep amplitudes within the same
    # calibrated range as the clownfish so the blade stays near the root.
    rate=float(np.clip(1.19-length_frac*1.46,.80,1.05))
    axial=float(np.clip((y1-y0) * (0.072 if asset_id in (3,4,9,10,11,40) else .114),2.0,5.8))
    return Image.fromarray(base),fin,(rx,ry,px,py,rate,axial)
