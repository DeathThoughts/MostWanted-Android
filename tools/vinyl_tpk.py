"""Experimental Xbox P8 TPK writer from decompressed PC vinyl records.
No game files are modified. Only structural compatibility tested, not rendering.
"""
import argparse
import struct
from pathlib import Path
from vinyl_pixels import convert

def u32(b,o): return struct.unpack_from('<I',b,o)[0]
def put(b,o,v): struct.pack_into('<I',b,o,v)
def chunk(k,b): return struct.pack('<II',k,len(b))+b
def align(n,a): return (n+a-1)&-a

def walk(b,start=0,end=None):
    if end is None: end=len(b)
    while start<end:
        if start+8>end: raise ValueError('truncated chunk header')
        k,n=struct.unpack_from('<II',b,start)
        stop=start+8+n
        if stop>end: raise ValueError('chunk outside parent')
        yield k,start+8,n
        if k&0x80000000: yield from walk(b,start+8,stop)
        start=stop

def one(b,k):
    rows=[(o,n) for t,o,n in walk(b) if t==k]
    if len(rows)!=1: raise ValueError(f'expected one chunk {k:08x}')
    o,n=rows[0]
    return b[o:o+n]

def bhash(b):
    h=0xffffffff
    for c in b: h=(h*33+c)&0xffffffff
    return h

def jdlz_literals(raw):
    # Literal-only JDLZ for format validation, not final compression.
    out=bytearray(b'JDLZ\x02\x10\x00\x00'+struct.pack('<II',len(raw),0))
    for i in range(0,len(raw),8):
        out.append(0)
        if i==0: out.append(0)
        out.extend(raw[i:i+8])
    if len(raw)%8==0: out.append(0)
    put(out,12,len(out))
    return bytes(out)

def build(pc_blocks,xbox_pack,mask_record,color_record,car):
    if not car or len(car)>15 or not all(c in 'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_' for c in car):
        raise ValueError('invalid internal car ID')
    info=bytearray(one(xbox_pack,0x33310001))
    head=bytearray(one(xbox_pack,0x33320001))
    if len(info)!=124 or len(head)!=24: raise ValueError('unexpected Xbox pack header')
    path=f'Vehicles\\Cars\\MW\\{car}\\{car}_vinyls.tpk'.encode('ascii')
    if len(path)>=64: raise ValueError('pack path too long')
    info[0x20:0x60]=path.ljust(64,b'\0')
    put(info,0x60,bhash(path)); put(head,12,bhash(path))
    templates=[bytes(mask_record[-172:]),bytes(color_record[-172:])]
    for rec in templates:
        if len(rec)!=172 or u32(rec,0x38)!=0x02000200 or u32(rec,0x7c)!=0xb or u32(rec,0x30)!=1024:
            raise ValueError('unexpected P8 template record')
    rows=[]
    for raw in pc_blocks:
        rec=raw[-144:]
        if u32(rec,0x84)!=0x15: raise ValueError('unsupported PC format')
        h=u32(rec,24)
        mask=rec[:24].rstrip(b'\0').endswith(b'MASK') or u32(rec,0x44)==0
        rows.append((h,rec,convert(raw,512),mask))
    rows.sort(key=lambda row:row[0])
    if not rows or len({r[0] for r in rows})!=len(rows): raise ValueError('empty or duplicate texture hashes')
    hashes=b''.join(struct.pack('<II',r[0],0) for r in rows)
    def headers(table):
        x=chunk(0x33310001,info)+chunk(0x33310002,hashes)+chunk(0x33310003,table)
        first=chunk(0,bytes(48))+chunk(0xb3310000,x)
        first+=chunk(0,bytes(align(8+len(first)+8,128)-(8+len(first)+8)))
        second=chunk(0x33320001,head)+chunk(0,bytes(80))
        return first,second
    first,second=headers(bytes(len(rows)*24))
    data_start=8+len(first)+8+len(second)+8
    data=bytearray(b'\x11'*(align(data_start,128)-data_start))
    table=bytearray(); logical=0
    for h,src,pixels,mask in rows:
        rec=bytearray(templates[0 if mask else 1])
        rec[:28]=src[:28]
        rec[0x44:0x74]=src[0x44:0x74]
        put(rec,0x24,logical); put(rec,0x28,logical+512*512)
        put(rec,0x2c,512*512); put(rec,0x30,1024); put(rec,0x34,512*512)
        raw=pixels+bytes(12)+rec
        enc=jdlz_literals(raw)
        table.extend(struct.pack('<6I',h,data_start+len(data),len(enc),len(raw),256,0))
        data.extend(enc)
        data.extend(bytes(align(data_start+len(data),64)-(data_start+len(data))))
        logical+=512*512+1024
    first,second=headers(table)
    out=chunk(0xb3300000,first+chunk(0xb3320000,second+chunk(0x33320002,data)))
    assert one(out,0x33310003)==table
    return out

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('car'); p.add_argument('xbox_pack',type=Path)
    p.add_argument('mask_record',type=Path); p.add_argument('color_record',type=Path)
    p.add_argument('output',type=Path); p.add_argument('pc_blocks',type=Path,nargs='+')
    a=p.parse_args()
    a.output.write_bytes(build([x.read_bytes() for x in a.pc_blocks],a.xbox_pack.read_bytes(),a.mask_record.read_bytes(),a.color_record.read_bytes(),a.car))
