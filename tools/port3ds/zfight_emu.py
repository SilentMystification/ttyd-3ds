# Emulates the PICA f24 vertex stage for the layers of the poses in a game log with zlog2 (see console_session/charz.json). usage: zfight_emu.py game_log.txt
import re,struct,random,math,statistics,sys
import numpy as np
def t(x):  # f32 -> f24 truncate
    x=np.float32(x)
    b=struct.unpack('<I',struct.pack('<f',float(x)))[0]&0xFFFFFF80
    return float(struct.unpack('<f',struct.pack('<I',b))[0])
L=open(sys.argv[1]).read().splitlines()
mats=[]  # (frame-order list)
for i,l in enumerate(L):
    m=re.search(r'zlog2m: n (\d+) (.*) p (\S+) (\S+)',l)
    if m:
        v=list(map(float,m[2].split())); mats.append((int(m[1]),np.array(v).reshape(3,4),float(m[3]),float(m[4])))
pm={}
for l in L:
    m=re.search(r'zlog2: n (\d+) pose (\d+) grp (\d+)',l)
    if m: pm[int(m[1])]=(int(m[2]),int(m[3]))
# take final complete sweep: last occurrence per (pose,grp)
last={}
for n,M,p5,p6 in mats:
    if n in pm: last[pm[n]]=(M,p5,p6)
poses=sorted(set(k[0] for k in last))
random.seed(1)
def depth(M,p5,p6,x_eye,mode24,nraise=None):
    # x_eye: exact eye point; local = M^-1 x
    A=np.vstack([M,[0,0,0,1]]); l=np.linalg.solve(A,np.append(x_eye,1))[:3]
    if nraise:
        f=p6/p5; n=nraise; p5=-n/(f-n); p6=-n*f/(f-n)
    z=p5*x_eye[2]+p6; w=-x_eye[2]
    d_ex=1+z/w
    if not mode24: return d_ex,d_ex
    # f24 emulation: premultiplied rows
    rz=[t(np.float32(p5)*np.float32(M[2][j])+(np.float32(p6) if j==3 else 0)) for j in range(4)]
    rw=[t(-np.float32(M[2][j])) for j in range(4)]
    lv=[t(c) for c in l]+[1.0]
    def dp(r):
        s=0.0
        for a,b in zip(r,lv):
            s=t(np.float32(s)+np.float32(t(np.float32(a)*np.float32(b))))
        return s
    zc,wc=dp(rz),dp(rw)
    rc=t(1.0/np.float32(wc)); 
    return d_ex,1+t(np.float32(zc)*np.float32(rc))
import itertools
for tag,nr in (('orig',None),('n=16',16.0)):
    allerr=[];tie_fail=0;tie_n=0;units=[]
    for p in poses:
        gs=[(k[1],v) for k,v in last.items() if k[0]==p]
        # world point = eye position of group 0 origin shifted in x/y within the plane (plane normal ~ eye z? use eye point with fixed ze of first group)
        M0=gs[0][1][0]
        for trial in range(20):
            x=np.array([M0[0][3]+random.uniform(-15,15),M0[1][3]+random.uniform(-15,15),M0[2][3]])
            res=[]
            for g,(M,p5,p6) in gs:
                ex,em=depth(M,p5,p6,x,True,nr)
                res.append(em-ex)
            allerr+= [abs(e) for e in res]
            # coplanar pair: same x -> true tie; later layer fails if its d24 > earlier d24
            for i in range(len(res)-1):
                tie_n+=1; 
                if res[i+1]>res[i]: tie_fail+=1
    w=700.0; slope=(1.0/w**2) * (nr or 1.0)
    print(tag,'abs err depth: mean %.2e p95 %.2e max %.2e | in D24 steps(6e-8): mean %.2f max %.2f | units at d=700: mean %.4f max %.4f | coplanar tie fail %.1f%%'%(
        np.mean(allerr),np.percentile(allerr,95),max(allerr),np.mean(allerr)/6e-8,max(allerr)/6e-8,np.mean(allerr)/slope,max(allerr)/slope,100*tie_fail/tie_n))
