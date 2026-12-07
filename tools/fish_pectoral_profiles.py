"""Shared per-species data for the small independently animated fins."""
import numpy as np
from PIL import Image

# ID: root x/y within opaque side bounds, blade length and half span in
# 2x width/height units (fractions), trailing drop in blade lengths,
# fin-tip RGB, base opacity, static painted-fin cover strength, shape_style.
# shape_style: "round" (宽圆扇形), "pointed" (尖翼扇形), "delicate" (轻透薄翼)
PROFILES = {
    2:  (.71,.57,.120,.068,.25,(155,212,232),138,.52,"delicate"),  # neon tetra
    3:  (.67,.51,.168,.058,.36,(196,192,168),158,.64,"pointed"),   # angelfish
    4:  (.74,.50,.162,.078,.28,(132,196,188),168,.65,"pointed"),   # discus
    5:  (.73,.61,.235,.112,.44,(240,234,212),182,.77,"round"),     # goldfish
    6:  (.72,.55,.132,.086,.28,(176,192,222),136,.42,"delicate"),  # guppy
    7:  (.69,.65,.175,.092,.40,(232,212,174),172,.65,"round"),     # corydoras
    8:  (.69,.58,.182,.108,.28,(246,142,42), 196,.74,"round"),     # clownfish (unified!)
    9:  (.75,.57,.170,.085,.28,(96,162,246), 184,.67,"pointed"),   # blue tang
    10: (.73,.58,.168,.094,.36,(242,222,82), 178,.72,"pointed"),   # yellow tang
    11: (.71,.59,.170,.086,.36,(235,198,132),168,.67,"pointed"),   # butterflyfish
    12: (.73,.58,.140,.098,.32,(226,204,132),158,.54,"round"),     # boxfish
    13: (.73,.60,.148,.094,.30,(212,216,202),160,.55,"pointed"),   # cardinalfish
    40: (.72,.58,.178,.094,.28,(146,174,232),182,.67,"pointed"),   # emperor angelfish
    41: (.72,.59,.148,.094,.32,(214,126,208),156,.55,"delicate"),  # royal gramma
    42: (.77,.63,.142,.088,.34,(216,168,176),148,.54,"delicate"),  # purple firefish
    43: (.69,.62,.168,.112,.36,(232,108,56), 184,.62,"round"),     # flame hawkfish
}


def components(image, asset_id):
    """Return restored side texture, moving blade, anchors and swim cadence."""
    fx,fy,length_frac,span_frac,drop,tip,opacity,cover,style=PROFILES[asset_id]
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
    # 按鱼种区分胸鳍轮廓：圆扇形(宽圆饱满)、尖翼形(前缘锐利)、轻透薄翼(细窄柔滑)
    if style == "round":
        blade_span=.35+span*(.46+.64*ut)*np.sin(np.pi*np.clip(ut*.96,0,1))**.46
    elif style == "pointed":
        blade_span=.28+span*(.56+.42*(1-ut))*np.sin(np.pi*ut)**.62
    else:
        blade_span=.26+span*(.40+.48*ut)*np.sin(np.pi*ut)**.56
    q=(gy-mid)/np.maximum(0.25,blade_span)
    keep=(t>=-.05)&(t<=1.04)&(abs(q)<=1)

    # 真实半透明薄纱鳍膜 + 清晰放射状鳍条(fin rays)，避免单调纯色模糊椭圆
    body_sample=np.median(rgba[np.clip(np.arange(int(ry)-1,int(ry)+2),0,h-1),
                                   np.clip(int(rx+1),0,w-1),:3],axis=0)
    root_col=body_sample*.48+origin*.52
    ratio=(.22+.62*ut)[:,:,None]
    colored=root_col*(1-ratio)+origin*ratio
    # 放射状鳍条：5~7 根清晰细亮鳍条从鳍根向鳍缘发散
    ray_angle=np.arctan2(gy-py, np.maximum(0.15, px-gx+0.35))
    ray_freq=19.0 if style=="round" else 23.0
    ray_wave=0.5+0.5*np.cos(ray_freq*ray_angle)
    ray_ridge=ray_wave**2.4
    # 鳍条提亮并与略透的鳍膜拉开层次，远端更薄透
    colored=colored*(0.84+0.28*ray_ridge[:,:,None]) + 16.0*ray_ridge[:,:,None]*(1.0-0.35*ut[:,:,None])
    # 前缘(上边缘)稍厚微亮，小丑鱼与鹰鱼外缘带轻微深色收边提升辨识度
    leading_edge=keep&(q<-0.68)
    colored[leading_edge]=colored[leading_edge]*1.08 + 10.0
    if asset_id in (8, 43):
        rim=keep&((ut>0.82)|(abs(q)>0.84))
        colored[rim]*=0.52
    elif asset_id in (9, 10, 40):
        # 吊类/皇后神仙加柔和淡亮外缘，确保深色鱼体上也能清晰看到扇动
        rim=keep&(ut>0.74)
        colored[rim]=colored[rim]*0.78 + np.array([245.,242.,210.])*0.22
    else:
        rim=keep&(abs(q)>0.84)
        colored[rim]*=0.86

    # 鳍膜半透明、鳍条处不透明度更高，边缘自然羽化
    edge_fade=np.clip((1.0-abs(q))*4.5,0,1)*np.clip((1.04-t)*5.0,0,1)
    membrane_a=0.68+0.32*ray_ridge
    alpha=np.where(keep, opacity*edge_fade*membrane_a*(0.96-0.34*ut), 0)
    fin=Image.fromarray(np.dstack((np.clip(colored,0,255),np.clip(alpha,0,255))).astype(np.uint8),"RGBA")
    fin=fin.resize((fw,fh),Image.Resampling.LANCZOS)
    rate=float(np.clip(1.19-length_frac*1.46,.80,1.05))
    axial=float(np.clip((y1-y0) * (0.072 if asset_id in (3,4,9,10,11,40) else .114),2.0,5.8))
    return Image.fromarray(base),fin,(rx,ry,px,py,rate,axial)
