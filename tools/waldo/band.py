import sys, math; sys.path.insert(0,'.')
from art64 import *
PAL.update({'Rc':(222,40,44),'Rd':(170,26,32),'Rl':(250,110,100),'Y':(250,206,70),'Yd':(210,160,40),
            'C':(248,240,226),'Ka':(36,36,40),'Kb':(70,70,78),'O':(236,170,90),'Od':(196,130,60),'S':(250,250,250)})
def line(s,x0,y0,x1,y1,c,w=1.0):
    n=int(max(abs(x1-x0),abs(y1-y0))*2)+1
    for i in range(n+1):
        t=i/n; x=x0+(x1-x0)*t; y=y0+(y1-y0)*t
        s.fill(ell(x,y,w,w),c) if w>0.6 else s.put(x,y,c)
def guitarist(mood='happy',strum=0):
    s=Spr(); cx,cy,r=32,30,19
    # legs + sneakers
    for lx in (25,39):
        s.shape(rrect(lx-2,49,lx+2,57,1.5),'W',shade=('G',lambda x,y,lx=lx:x>lx))
        s.shape(rrect(lx-6+(0 if lx<32 else 2),56,lx+4+(0 if lx<32 else 2),61,2.2),'Ka',hi=('S',lambda x,y:y>59.5))
    # body: white head sphere, black tee on the lower part
    sph=ell(cx,cy+4,r+1,r+2)
    s.shape(sph,'W',shade=('G',lambda x,y:(x-cx)*0.35+(y-cy)>r*0.5))
    low=lambda x,y: sph(x,y) and y>cy+9
    s.fill(low,'Ka'); s.fill(lambda x,y: low(x,y) and x>cx+8,'Kb')
    s.fill(lambda x,y: sph(x,y) and abs(y-(cy+9.5))<0.7,'K')
    for (x,y) in ((19,43),(20,42),(19,44),(18,45),(20,44),(19,46)): s.put(x,y,'S')      # lightning bolt
    # backwards cap: red dome, strap window at the front-back, brim out to the left
    s.shape(AND(ell(cx+1,cy-4,r+1,r-3),lambda x,y:y<cy-2),'Rc',shade=('Rd',lambda x,y:x<cx-8),hi=('Rl',lambda x,y:x>cx+6 and y<cy-12))
    s.shape(ell(cx-20,cy-3,8,3.2),'Rc',shade=('Rd',lambda x,y:y>cy-2.5))
    s.shape(rrect(cx-3,cy-17,cx+7,cy-9,2),'Ka'); s.fill(rrect(cx-2,cy-12,cx+6,cy-9.5,0.5),'Rc')
    for x in (cx-1,cx+1,cx+3,cx+5): s.put(x,cy-11,'Ka')
    s.shape(ell(cx+1,cy-22,2.2,1.4),'Rc')
    visor(s,cx+2,cy+2,30,mood)
    # guitar: generic red electric, body lower-left, neck up to the right, below the visor
    gb=lambda x,y: ell(17,51,8,6.2)(x,y) or ell(24,48,5.5,5)(x,y)
    s.shape(gb,'Rc',shade=('Rd',lambda x,y:y>54))
    s.fill(AND(gb,lambda x,y: ell(20,50,4.8,3.2)(x,y)),'S')
    for (x,y) in ((18,49.5),(21,50.5)): s.fill(rrect(x-0.6,y-1.5,x+0.6,y+1.5,0.4),'Ka')
    for i in range(23):
        x=27+i*1.25; y=47-i*0.55
        s.fill(ell(x,y,1.3,1.3),'O')
        if i%3==0: s.put(x,y,'Od')
    s.shape(rrect(54,31,61,35,1.6),'O',shade=('Od',lambda x,y:y>33.5))
    for x in (55,57,59,61): s.put(x,29.5,'Ka')
    # hands with studded wristbands
    s.shape(ell(49,37,3.4,3.2),'W',shade=('G',lambda x,y:y>38)); s.fill(rrect(46,39,52,41.5,1),'Ka'); s.put(48,40,'S'); s.put(50,40,'S')
    hy=48+strum
    s.shape(ell(23,hy,3.4,3.2),'W',shade=('G',lambda x,y:y>hy+1)); s.fill(rrect(16,hy-3,22,hy-0.5,1),'Ka'); s.put(18,hy-2,'S'); s.put(20,hy-2,'S')
    return s
def drummer(mood='happy',hit=0):
    s=Spr(); cx,cy,r=32,27,18
    # sticks + raised hands (alternate)
    for side,up in ((-1,hit==0),(1,hit==1)):
        hx=cx+side*21; hy=24 if up else 30
        line(s,hx,hy,hx+side*4,hy-(15 if up else 9),'O',0.8)
        s.fill(ell(hx+side*4,hy-(15 if up else 9),1.4,1.4),'O')
        s.shape(ell(hx,hy,3.6,3.4),'W',shade=('G',lambda x,y,hy=hy:y>hy+1))
        s.fill(rrect(hx-3,hy+2.5,hx+3,hy+4.5,1),'Rc')
    # head
    s.shape(ell(cx,cy,r,r),'W',shade=('G',lambda x,y:(x-cx)*0.35+(y-cy)>r*0.5))
    # bandana band + knot to the right
    s.shape(AND(ell(cx,cy,r+0.6,r+0.6),lambda x,y: cy-14<y<cy-8),'Rc',shade=('Rd',lambda x,y:y>cy-9.5))
    s.shape(AND(ell(cx,cy,r+0.6,r+0.6),lambda x,y: y<=cy-14),'Rc',hi=('Rl',lambda x,y:x<cx-4))
    s.shape(ell(cx+19,cy-12,4,2.4),'Rc'); s.shape(ell(cx+21,cy-8,2.4,3.4),'Rc',shade=('Rd',lambda x,y:x>cx+21))
    visor(s,cx,cy+1,28,mood)
    # cymbals on stands
    for (x,y,dy) in ((8,40,1 if hit==0 else 0),(56,38,1 if hit==1 else 0)):
        line(s,x,y+2,x,62,'Ka',0.6)
        s.shape(ell(x,y+dy,7.5,2.0),'Y',shade=('Yd',lambda xx,yy,y=y,dy=dy:yy>y+dy+0.6))
        s.fill(ell(x,y+dy-0.4,1,0.8),'Ka')
    # toms
    for (x,y) in ((15,48),(49,48)):
        s.shape(rrect(x-7,y-3,x+7,y+5,2),'Rc',shade=('Rd',lambda xx,yy:yy>y+3))
        s.shape(ell(x,y-3,7,2),'C')
        line(s,x-7,y+3,x+7,y+3,'Kb',0)
    # bass drum with a star
    s.shape(ell(32,52,12,11),'Rc'); s.fill(ell(32,52,10,9),'C')
    for k in range(5):
        a=math.radians(-90+k*72); b=math.radians(-90+k*72+36)
        line(s,32,52,32+6*math.cos(a),52+6*math.sin(a),'Rc',1.0)
    s.fill(ell(32,52,2.6,2.6),'Rc')
    for x in (24,40): line(s,x,60,x-2+(x>32)*4,63,'Ka',0.6)
    return s
