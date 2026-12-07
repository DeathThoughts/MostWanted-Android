package com.racas.mostwanted;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
public final class EaHuffTest {
    private static byte[] sample(int method) {
        String bits="110"+"100"+"100"+"0"+"1"+"100"+"0"+"01000001"+"1"+"111"+"1"+"100"+"1";
        int extra=(method&0x100)!=0?3:0;
        int n=22+extra+(bits.length()+7)/8;
        ByteBuffer b=ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN);
        b.put(new byte[]{'H','U','F','F'}).putInt(0x1001).putInt(5).putInt(n-16);
        b.put((byte)(method>>>8)).put((byte)method);
        for(int i=0;i<extra;i++) b.put((byte)0);
        b.put(new byte[]{0,0,5,1});
        byte[] a=b.array();
        for(int i=0;i<bits.length();i++) if(bits.charAt(i)=='1') a[22+extra+i/8]|=(byte)(1<<(7-i%8));
        return a;
    }
    private static void expect(int method,byte[] wanted) {
        if(!Arrays.equals(EaHuff.decode(sample(method),5),wanted)) throw new AssertionError("method "+method);
    }
    private static void rejects(byte[] b,int n) {
        try { EaHuff.decode(b,n); } catch(IllegalArgumentException ok) { return; }
        throw new AssertionError("accepted malformed data");
    }
    public static void main(String[] args) {
        expect(0x30fb,new byte[]{0,65,65,65,65});
        expect(0x31fb,new byte[]{0,65,65,65,65});
        expect(0x32fb,new byte[]{0,65,(byte)130,(byte)195,4});
        expect(0x34fb,new byte[]{0,65,(byte)195,(byte)134,(byte)138});
        byte[] b=sample(0x30fb);
        for(int n=0;n<b.length;n++) rejects(Arrays.copyOf(b,n),5);
        rejects(b,4);
        System.out.println("EA HUFF synthetic tests passed");
    }
}
