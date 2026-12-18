# 64x64 pixel-art pet. The visor is the 1.47" LCD: 320x172 = 1.86 : 1.
import math
N = 64
VIS_AR = 320/172
PAL = {
 0:None,'K':(48,34,28),'T':(226,196,155),'t':(196,160,116),'u':(170,134,94),'h':(244,224,194),
 'W':(242,243,246),'G':(196,200,208),'g':(150,155,166),'B':(6,7,14),'L':(64,150,255),'b':(26,90,215),
 'q':(18,58,160),'w':(255,255,255),'c':(160,210,255),'k':(22,22,24),'d':(88,56,34),'D':(128,86,50),
 'n':(28,46,112),'R':(160,40,52),'P':(236,110,110),'N':(46,70,150),'s':(240,214,180),'r':(220,64,64),'gi':(236,232,220),'gs':(204,198,184),
}
class Spr:
    def __init__(s,n=N): s.n=n; s.g=[[0]*n for _ in range(n)]
    def put(s,x,y,c):
        x=int(round(x)); y=int(round(y))
        if 0<=x<s.n and 0<=y<s.n: s.g[y][x]=c
    def fill(s,pred,c):
        for y in range(s.n):
            for x in range(s.n):
                if pred(x+0.5,y+0.5): s.g[y][x]=c
    def shape(s,pred,c,outline=True,shade=None,hi=None):
        if outline:
            s.fill(lambda x,y: any(pred(x+dx,y+dy) for dx,dy in ((1,0),(-1,0),(0,1),(0,-1))),'K')
        s.fill(pred,c)
        if shade: s.fill(lambda x,y: pred(x,y) and shade[1](x,y), shade[0])
        if hi:    s.fill(lambda x,y: pred(x,y) and hi[1](x,y), hi[0])
    def arc(s,cx,cy,rx,ry,a0,a1,c,step=2):
        a=a0
        while a<=a1:
            s.put(cx+rx*math.cos(math.radians(a))-0.5, cy+ry*math.sin(math.radians(a))-0.5, c); a+=step
def ell(cx,cy,rx,ry): return lambda x,y: ((x-cx)/rx)**2+((y-cy)/ry)**2<=1
def rrect(x0,y0,x1,y1,r):
    def f(x,y):
        if x<x0 or x>x1 or y<y0 or y>y1: return False
        cx=min(max(x,x0+r),x1-r); cy=min(max(y,y0+r),y1-r)
        return (x-cx)**2+(y-cy)**2<=r*r
    return f
def AND(a,b): return lambda x,y:a(x,y) and b(x,y)
def NOT(a): return lambda x,y: not a(x,y)

def visor(s,cx,cy,w,mood='happy'):
    h=w/VIS_AR
    s.shape(rrect(cx-w/2,cy-h/2,cx+w/2,cy+h/2,h*0.22),'B',outline=False)
    for i in range(3): s.put(cx-w/2+2+i,cy-h/2+1.2,'c')          # glass glint
    s.put(cx-w/2+1.6,cy-h/2+2.2,'c')
    er=h*0.26; gap=w*0.27; ey=cy+h*0.04
    for sx in (-1,1):
        ex=cx+sx*gap
        if mood in ('blink','sleepy'):
            s.arc(ex,ey-1,er*0.9,er*0.7,20,160,'L',4)            # closed: a curve
        else:
            s.fill(ell(ex,ey,er,er),'b')
            s.fill(ell(ex,ey,er-1.1,er-1.1),'L')
            s.fill(ell(ex+er*0.22,ey+er*0.25,er*0.5,er*0.5),'q')
            s.fill(ell(ex-er*0.35,ey-er*0.38,er*0.24,er*0.24),'w')
            s.put(ex+er*0.35,ey+er*0.35,'c')
            if mood=='sad':
                for i in range(-2,3): s.put(ex+i, ey-er-2.2+(i*sx)*0.5,'L')
            elif mood!='wow':
                s.arc(ex,ey-er-0.2,er*0.5,er*0.35,215,325,'L',10)  # brow
    my=cy+h*0.33
    if mood=='sad':    s.arc(cx,my+2.5,3,1.8,205,335,'L',6)
    elif mood=='wow':  s.fill(ell(cx,my,1.6,2.0),'L')
    elif mood=='sleepy':
        for i in range(-1,2): s.put(cx+i-0.5,my,'L')
    else:              s.arc(cx,my-1.5,3.4,2.2,25,155,'L',5)

def head(s,cx,cy,r):
    s.shape(ell(cx,cy,r,r),'W',shade=('G',lambda x,y:(x-cx)*0.35+(y-cy)>r*0.5),
            hi=('w',lambda x,y:(x-cx)**2+(y-cy)**2<(r*0.9)**2 and (x-cx)*0.6+(y-cy)<-r*0.62))

def hat(s,cx,top,brim_y,brim_rx,crown_w,scale=1.0):
    cw=crown_w/2
    crown=AND(rrect(cx-cw,top,cx+cw,brim_y,5*scale),NOT(ell(cx,top-0.8,4.4*scale,5.6*scale)))
    s.shape(crown,'T',shade=('t',lambda x,y:x>cx+cw*0.45),hi=('h',lambda x,y:x<cx-cw*0.55))
    s.fill(AND(crown,lambda x,y:brim_y-4*scale<y<brim_y-0.5),'u')      # band
    brim=ell(cx,brim_y+0.5,brim_rx,4.4*scale)
    s.shape(brim,'T',shade=('t',lambda x,y:y>brim_y+1.6*scale),hi=('h',lambda x,y:y<brim_y-1.2*scale))

def pod(mood='happy'):
    s=Spr()
    s.shape(rrect(19,54,45,60,2),'G')
    s.shape(ell(32,34,18,23),'W',shade=('G',lambda x,y:(x-32)*0.4+(y-34)>10),hi=('w',lambda x,y:(x-32)+(y-34)*0.7<-14))
    s.fill(lambda x,y: abs(y-41)<0.6 and ell(32,34,18,23)(x,y),'g')
    w=22; h=w/VIS_AR
    s.shape(rrect(32-w/2,28-h/2,32+w/2,28+h/2,2.5),'B')
    for i,x in enumerate((26,32,38)): s.fill(ell(x,28,1.7,1.7),'L' if i!=1 else 'c')
    return s
def baby(mood='happy'):
    s=Spr()
    s.fill(lambda x,y: abs(x-32)<0.8 and 13<y<20,'K'); s.shape(ell(32,12,2.4,2.4),'L')
    head(s,32,38,19)
    visor(s,32,39,28,mood)
    return s
def child(mood='happy'):
    s=Spr()
    head(s,32,40,23)
    hat(s,32,5,22,30,30)
    visor(s,32,41,33,mood)
    return s
def adult(mood='happy'):
    s=Spr(); cx,cy,r=32,39,23
    sph=ell(cx,cy,r,r)
    s.shape(rrect(3,43,11,51,3),'T',hi=('h',lambda x,y:x<6))           # left hand, like the right one
    s.shape(rrect(53,43,61,51,3),'T',shade=('t',lambda x,y:x>58))
    s.shape(sph,'W',shade=('G',lambda x,y:(x-cx)*0.35+(y-cy)>r*0.5))
    low=lambda x,y: sph(x,y) and y>cy+7
    s.fill(low,'T'); s.fill(lambda x,y: low(x,y) and (x-cx)*0.45+(y-cy)>13,'t')
    s.fill(lambda x,y: sph(x,y) and abs(y-(cy+7.5))<0.7,'K')
    s.fill(lambda x,y: low(x,y) and abs(y-(cy+14))<0.6,'u')
    for dx in (-8,8): s.fill(lambda x,y,dx=dx: low(x,y) and abs(x-(cx+dx))<0.6 and y>cy+14,'u')
    s.fill(lambda x,y: low(x,y) and abs(x-cx)<0.6 and cy+8<y<cy+14,'u')
    hat(s,32,4,20,29,28)
    visor(s,32,36,31,mood)
    return s
def judo(mood='happy'):
    # The explorer's own round body and mitts in a judo gi: off-white jacket with
    # crossed lapels, black belt with a knot, a red headband (hachimaki).
    s=Spr(); cx,cy,r=32,39,23
    sph=ell(cx,cy,r,r)
    s.shape(rrect(3,43,11,51,3),'T',hi=('h',lambda x,y:x<6))
    s.shape(rrect(53,43,61,51,3),'T',shade=('t',lambda x,y:x>58))
    s.shape(sph,'W',shade=('G',lambda x,y:(x-cx)*0.35+(y-cy)>r*0.5))
    low=lambda x,y: sph(x,y) and y>cy+7
    s.fill(low,'gi'); s.fill(lambda x,y: low(x,y) and (x-cx)*0.45+(y-cy)>17.5,'gs')
    s.fill(lambda x,y: sph(x,y) and abs(y-(cy+7.5))<0.7,'K')            # collar seam
    for t in range(6):                                                  # lapels, left over right
        y=cy+8+t; xl=cx-10+t*1.8; xr=cx+9-t*1.7
        s.put(xr,y,'g'); s.put(xr-1,y,'g'); s.put(xr-2,y,'gs')
        s.put(xl,y,'g'); s.put(xl+1,y,'g'); s.put(xl+2,y,'gs'); s.put(xl+3,y,'gs')
    s.fill(lambda x,y: sph(x,y) and cy+13.5<y<cy+16.6,'k')              # belt, knot, ends
    s.fill(rrect(cx-3,cy+12.6,cx+3,cy+17.4,1),'k')
    for i in range(6): s.put(cx-2-i*0.5,cy+17+i,'k'); s.put(cx-1-i*0.5,cy+17+i,'k')
    for i in range(5): s.put(cx+1+i*0.6,cy+17+i,'k'); s.put(cx+2+i*0.6,cy+17+i,'k')
    s.fill(lambda x,y: low(x,y) and y>cy+17 and abs(x-(cx+12))<0.6,'g')  # trouser fold
    s.fill(lambda x,y: sph(x,y) and 19.5<y<23.5,'r')                    # headband
    s.fill(lambda x,y: sph(x,y) and 20.5<y<21.5 and x<cx,'P')
    def seg(x0,y0,x1,y1,w):
        def f(x,y):
            dx,dy=x1-x0,y1-y0; t=max(0,min(1,((x-x0)*dx+(y-y0)*dy)/(dx*dx+dy*dy)))
            return (x-x0-t*dx)**2+(y-y0-t*dy)**2<=w*w
        return f
    s.shape(seg(48,22,58,19,1.3),'r'); s.shape(seg(48,22,57,27,1.3),'r')
    s.fill(ell(48,22,1.8,1.8),'r')
    visor(s,32,36,31,mood)
    return s
def coffee(mood='happy'):
    s=Spr()
    for lx in (25,39):
        s.shape(rrect(lx-1.5,48,lx+1.5,58,1.5),'n',shade=('N',lambda x,y,lx=lx:x<lx))
        s.shape(ell(lx+(-1.5 if lx<32 else 1.5),60,5,2.8),'W',shade=('G',lambda x,y:y>61))
    s.shape(AND(ell(11,32,7,8),NOT(ell(11,32,3.4,4.4))),'W',shade=('G',lambda x,y:y>35))
    cup=lambda x,y: 16<=y<=50 and abs(x-32)<=21-(y-16)*0.15 and rrect(8,16,56,50,7)(x,y)
    s.shape(cup,'W',shade=('G',lambda x,y:x>45),hi=('w',lambda x,y:x<17))
    s.shape(ell(32,17,21,4.2),'d'); s.fill(ell(31,16.2,15,2.1),'D')
    s.shape(ell(36,8,3.4,4.2),'d',hi=('D',lambda x,y:x<35)); s.shape(ell(44,5,2.0,2.4),'d'); s.shape(ell(25,10,2.4,2.8),'d')
    s.shape(ell(41,2,1.2,1.3),'d')
    for i in range(6): s.put(53+i,38-i*0.6,'n'); s.put(53+i,39-i*0.6,'n')
    s.shape(ell(60,33,3.2,3.4),'W'); s.shape(rrect(58.5,26,61.5,31,1.4),'W')       # thumb up
    visor(s,32,33,30,mood)
    return s

# ── extras: hatless child, nightcap, little mitts for activities
def child_bare(mood='happy'):
    s=Spr(); head(s,32,40,23); visor(s,32,41,33,mood); return s
def nightcap(s):
    # A soft stocking cap: a rounded dome over the head that tapers along a
    # curve, flops over to the right and hangs down, ending in a pompom.
    # Warm red with a cream band, so it stands out against the night room.
    def path(t):                      # 0 = crown, 1 = tip
        x = 32 + 26*t - 4*t*t
        y = 16 - 12*math.sin(t*2.6) + 22*t*t
        return x, y
    pts=[path(i/40) for i in range(41)]
    def cone(x,y):
        if ell(32,22,20,11)(x,y) and y<22.5: return True
        for i,(px,py) in enumerate(pts):
            r = 9.5*(1-i/40)+1.6
            if (x-px)**2+(y-py)**2<=r*r: return True
        return False
    s.shape(cone,'r',shade=('R',lambda x,y: (x-30)*0.8+(y-10)*0.9>20),hi=('P',lambda x,y: (x-22)+(y-12)*1.2<-2))
    s.shape(rrect(11,19,53,26,3.5),'h',shade=('t',lambda x,y:y>24))
    tx,ty=path(1.0)
    s.shape(ell(tx,ty+1,4.2,4.2),'h',shade=('t',lambda x,y:x>tx+1))
def mitt(s,x,y):
    s.shape(ell(x,y,3.4,3.0),'W',shade=('G',lambda xx,yy:yy>y+1))
