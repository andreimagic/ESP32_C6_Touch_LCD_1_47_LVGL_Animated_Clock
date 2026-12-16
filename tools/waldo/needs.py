import sys, math; sys.path.insert(0,'.')
from art64 import Spr, ell, rrect, AND, NOT, PAL
PAL.update({'A':(230,60,60),'a':(170,30,40),'e':(90,180,70),'m':(255,214,90),'M':(210,160,40),
            'z':(200,210,255),'o':(80,140,230),'O':(250,250,250),'x':(245,190,60),'p2':(240,170,150),'P2':(200,120,110)})
def icon_hungry():          # an apple
    s=Spr(16)
    s.shape(lambda x,y: ell(5.8,9.5,4.6,5.2)(x,y) or ell(10.2,9.5,4.6,5.2)(x,y),'A',shade=('a',lambda x,y:x>11 and y>8))
    s.put(4,7,'O'); s.put(4,8,'O')
    s.fill(lambda x,y: abs(x-8)<0.7 and 1.5<y<5,'K')
    s.shape(ell(10.6,3,2.6,1.4),'e')
    return s
def icon_sleepy():          # crescent moon + z
    s=Spr(16)
    s.shape(AND(ell(7,9,5.6,5.6),NOT(ell(9.6,7.4,4.6,4.6))),'m',shade=('M',lambda x,y:y>11))
    for i in range(4): s.put(10+i,2,'z'); s.put(10+i,5,'z'); s.put(13-i,2+i,'z')
    return s
def icon_bored():           # a toy ball
    s=Spr(16)
    b=ell(8,8.5,6.2,6.2)
    s.shape(b,'O')
    s.fill(AND(b,lambda x,y: x<6.2),'A'); s.fill(AND(b,lambda x,y: x>9.8),'o')
    s.fill(AND(b,lambda x,y: abs(y-8.5)<1.2 and 6.2<=x<=9.8),'x')
    s.put(5,5,'O')
    return s
def icon_sick():            # a plaster
    s=Spr(16)
    band=lambda x,y: abs((x-8)+(y-8))<4.2 and abs((x-8)-(y-8))<10.5
    s.shape(band,'p2',shade=('P2',lambda x,y:(x-8)-(y-8)>4))
    s.fill(lambda x,y: band(x,y) and abs((x-8)-(y-8))<3.4,'O')
    for (x,y) in ((7,7),(9,9),(9,7),(7,9)): s.put(x,y,'P2')
    return s
NEEDS=[('hungry',icon_hungry,(255,120,90)),('bored',icon_bored,(120,180,255)),
       ('sleepy',icon_sleepy,(200,180,255)),('sick',icon_sick,(255,150,170))]

# Rainbow beach ball: swirled gores around the centre (can spin by phase)
RAIN=[(235,64,64),(250,150,40),(250,220,60),(90,190,80),(60,140,230),(150,90,210)]
def icon_ball(phase=0.0):
    s=Spr(16)
    b=ell(8,8,6.6,6.6)
    s.shape(b,'O')
    for y in range(16):
        for x in range(16):
            px,py=x+0.5-8,y+0.5-8
            r=math.hypot(px,py)
            if r<=6.6:
                a=(math.atan2(py,px)+r*0.28+phase)%(2*math.pi)
                k=int(a/(2*math.pi)*6)%6
                PAL['_r%d'%k]=RAIN[k]; s.g[y][x]='_r%d'%k
    for (x,y) in ((5,4),(4,5),(5,5)): s.g[y][x]='O'        # shine
    return s
