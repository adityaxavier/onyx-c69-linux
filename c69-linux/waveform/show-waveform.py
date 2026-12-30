import sys,zlib,struct,json
d=open(sys.argv[1],'rb').read()
print('size field',struct.unpack_from('<I',d,4)[0],len(d),'crc',hex(struct.unpack_from('<I',d,0)[0]),'calc',hex(zlib.crc32(b'\0'*4+d[4:])&0xffffffff))
print({k:hex(d[o]) for k,o in dict(run_type=12,fpl_platform=13,mode_version=16,wf_version=17,subver=18,wf_type=19,panel_size=20,amepd=21,rev=22,hz_bcd=23,hz=24,vcom_off=25,fvsn=0x23,luts=0x24,mc=0x25,trc=0x26,adv=0x27).items()},'lot',struct.unpack_from('<H',d,14)[0])
mc,trc=d[0x25]+1,d[0x26]+1
print('cs1',sum(d[8:0x1f])&255==d[0x1f],'cs2',sum(d[0x20:0x2f])&255==d[0x2f])
temps=list(d[0x30:0x30+trc+1]);print('temps',temps)
x=d[0x1c]|d[0x1d]<<8|d[0x1e]<<16; n=d[x]; print('name',d[x+1:x+1+n]); mt=x+1+n+1
print('mode table',hex(mt), 'cs', (n+sum(d[x+1:x+1+n]))&255==d[mt-1])
def ptr(o):
    assert sum(d[o:o+3])&255==d[o+3],hex(o); return d[o]|d[o+1]<<8|d[o+2]<<16
def dec(o,exp=256):
    out=bytearray(); rep=1
    while True:
        c=d[o]
        if c==0xff: break
        if c==0xfc: rep^=1; o+=1; continue
        if rep: out+=bytes([c])*(d[o+1]+1); o+=2
        else: out.append(c); o+=1
    return bytes(out)
M={}
for m in range(mc):
    t=ptr(mt+4*m); M[m]=[dec(ptr(t+4*i)) for i in range(trc)]
    print('mode',m,'frames',[len(w)/256 for w in M[m]])
def seq(w,a,b): # old a -> new b, 5 bit
    r=''
    for f in range(len(w)//256):
        i=a*32+b; r+=str((w[f*256+i//4]>>(2*(i&3)))&3)
    return r
ti=max(i for i in range(trc) if temps[i]<=25)
print('at 25C band',temps[ti],temps[ti+1])
for m in range(mc):
    w=M[m][ti]
    print(m,'trans used',sum(1 for a in range(0,32,2) for b in range(0,32,2) if set(seq(w,a,b))-{'0'}), 'net max',max(abs(seq(w,a,b).count('1')-seq(w,a,b).count('2')) for a in range(0,32,2) for b in range(0,32,2)))
    for a,b in ((30,0),(0,30),(30,30),(0,0),(30,14)): print('   ',a,'->',b,seq(w,a,b))
print('DU (mode 1) driven frames per band:'); 
for i in range(trc): print(temps[i],'-',temps[i+1],'C:', seq(M[1][i],0,30).count('1'),'frames =',round(seq(M[1][i],0,30).count('1')*1000/d[24]),'ms; GC16',len(M[2][i])//256)
