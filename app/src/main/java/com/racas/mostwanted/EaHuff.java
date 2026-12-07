package com.racas.mostwanted;

import java.util.Arrays;

// EA Canada Huffman stream inside the Black Box HUFF wrapper.
// Format reference: https://problemkaputt.de/psx-spx.htm#cdromfilecompressioneamethodshuffman
final class EaHuff {
    private EaHuff() {}
    private static IllegalArgumentException bad(String s) {
        return new IllegalArgumentException("HUFF: " + s);
    }
    private static int le32(byte[] b, int p) {
        return (b[p] & 255) | ((b[p+1] & 255) << 8) |
               ((b[p+2] & 255) << 16) | ((b[p+3] & 255) << 24);
    }
    private static final class Bits {
        final byte[] data;
        final int end;
        long pos;
        Bits(byte[] data, int start, int end) {
            this.data=data; this.end=end; pos=(long)start*8;
        }
        int read(int n) {
            if (n<0 || n>26 || pos+n>(long)end*8) throw bad("truncated bitstream");
            int v=0;
            while(n-->0) {
                v=(v<<1)|((data[(int)(pos>>>3)]>>>(7-(int)(pos&7)))&1);
                pos++;
            }
            return v;
        }
        int number() {
            int n=2;
            while(read(1)==0) if(++n>25) throw bad("oversized variable integer");
            return (1<<n)-4+read(n);
        }
    }
    static byte[] decode(byte[] b,int expected) {
        if(b.length<22 || b[0]!='H' || b[1]!='U' || b[2]!='F' || b[3]!='F')
            throw bad("invalid wrapper");
        int size=le32(b,8), payload=le32(b,12);
        // HUFF counts only the compressed payload, unlike the JDLZ wrapper.
        if (payload < 6 || payload > b.length - 16) throw bad("invalid compressed size");
        int encoded=payload+16;
        if(size<0 || size>0xffffff || size!=expected || encoded<22 || encoded>b.length)
            throw bad("invalid wrapper sizes");
        Bits in=new Bits(b,16,encoded);
        int method=in.read(16), filter=method&0xfeff;
        if(filter!=0x30fb && filter!=0x32fb && filter!=0x34fb) throw bad("unknown method");
        if((method&0x100)!=0) in.read(24);
        if(in.read(24)!=size) throw bad("inner size mismatch");
        int escape=in.read(8);
        int[] counts=new int[17], first=new int[17], base=new int[17];
        int free=1,total=0,width=0,code=0;
        while(free!=0) {
            if(++width>16) throw bad("incomplete code tree");
            free<<=1;
            int n=in.number();
            if(n>free || n>256-total) throw bad("oversubscribed code tree");
            counts[width]=n; first[width]=code; base[width]=total;
            total+=n; free-=n; code=(code+n)<<1;
        }
        int[] symbols=new int[total];
        boolean[] used=new boolean[256];
        int prev=255;
        for(int i=0;i<total;i++) {
            int rank=in.number()+1;
            if(rank>256-i) throw bad("invalid symbol rank");
            do { prev=(prev+1)&255; if(!used[prev]) rank--; } while(rank!=0);
            symbols[i]=prev; used[prev]=true;
        }
        if(!used[escape]) throw bad("missing escape code");
        byte[] out=new byte[size];
        int p=0;
        for(;;) {
            int prefix=0,sym=-1;
            for(int len=1;len<=width;len++) {
                prefix=(prefix<<1)|in.read(1);
                int index=prefix-first[len];
                if(index>=0 && index<counts[len]) { sym=symbols[base[len]+index]; break; }
            }
            if(sym<0) throw bad("invalid code");
            if(sym==escape) {
                int run=in.number();
                if(run!=0) {
                    if(p==0 || run>size-p) throw bad("invalid repeat");
                    Arrays.fill(out,p,p+run,out[p-1]); p+=run; continue;
                }
                if(in.read(1)==1) break;
                sym=in.read(8);
            }
            if(p==size) throw bad("output overflow");
            out[p++]=(byte)sym;
        }
        if(p!=size) throw bad("output length mismatch");
        if(filter!=0x30fb) {
            int x=0,y=0;
            for(int i=0;i<size;i++) {
                x=(x+out[i])&255; y=(y+x)&255;
                out[i]=(byte)(filter==0x32fb?x:y);
            }
        }
        return out;
    }
}
