"""Experimental NFSMW PC BGRA -> Xbox P8 pixel conversion, not a TPK writer.
Input: decompressed PC vinyl block with 144-byte A8R8G8B8 record.
Output: Morton-order indices and 1024-byte BGRA palette, without record.
Requires Pillow. Not called by the Android installer.
"""
import argparse
import struct
from pathlib import Path
from PIL import Image

def morton(x,y,bits):
    return sum(((x>>i)&1)<<(2*i) | ((y>>i)&1)<<(2*i+1) for i in range(bits))

def swizzle(linear,size):
    if size<=0 or size & (size-1) or len(linear)!=size*size:
        raise ValueError("invalid square texture")
    bits=size.bit_length()-1
    xx=[morton(x,0,bits) for x in range(size)]
    yy=[morton(0,y,bits) for y in range(size)]
    dst=bytearray(len(linear))
    for y in range(size):
        for x in range(size):
            dst[xx[x]|yy[y]]=linear[y*size+x]
    return bytes(dst)

def unswizzle(data,size):
    if size<=0 or size & (size-1) or len(data)!=size*size:
        raise ValueError("invalid square texture")
    bits=size.bit_length()-1
    xx=[morton(x,0,bits) for x in range(size)]
    yy=[morton(0,y,bits) for y in range(size)]
    return bytes(data[xx[x]|yy[y]] for y in range(size) for x in range(size))

def convert(block,target=512):
    if len(block)<144 or target not in (256,512):
        raise ValueError("invalid input")
    rec=block[-144:]
    w,h=struct.unpack_from("<HH",rec,0x38)
    fmt=struct.unpack_from("<I",rec,0x84)[0]
    if w!=h or w not in (256,512,1024,2048) or fmt!=0x15 or w*h*4>len(block)-144:
        raise ValueError("not a supported PC A8R8G8B8 vinyl")
    im=Image.frombytes("RGBA",(w,h),block[:w*h*4],"raw","BGRA")
    # Resize channels independently to preserve mask values.
    if w!=target:
        im=Image.merge("RGBA",tuple(c.resize((target,target),Image.Resampling.BOX) for c in im.split()))
    r,g,b,a=im.split()
    if r.tobytes()==g.tobytes()==b.tobytes() and a.getextrema()[0]==a.getextrema()[1]:
        indices=r.tobytes()
        alpha=a.getextrema()[0]
        palette=bytes(v for c in range(256) for v in (c,c,c,alpha))
    else:
        q=im.quantize(colors=256,method=Image.Quantize.FASTOCTREE,dither=Image.Dither.NONE)
        indices=q.tobytes()
        pal=q.getpalette("RGBA")
        if pal is None or len(pal)%4: raise ValueError("missing RGBA palette")
        pal=(pal+[0]*1024)[:1024]
        palette=bytes(v for i in range(0,1024,4) for v in (pal[i+2],pal[i+1],pal[i],pal[i+3]))
    return swizzle(indices,target)+palette

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("input",type=Path)
    p.add_argument("output",type=Path)
    p.add_argument("--size",type=int,default=512,choices=(256,512))
    args=p.parse_args()
    args.output.write_bytes(convert(args.input.read_bytes(),args.size))
