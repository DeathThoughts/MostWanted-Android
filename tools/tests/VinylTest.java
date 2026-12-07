package com.racas.mostwanted;

import java.security.MessageDigest;
import java.util.Arrays;
import java.util.List;

/**
 * VinylConverter against tools/vinyl_pixels.py and tools/vinyl_tpk.py (Pillow 12, the hashes below) on synthetic
 * inputs, plus round trips and a colour picture read back through an independent parse. No game data.
 */
public final class VinylTest {
    static int failures = 0;

    static void check(boolean ok, String what) {
        if (!ok) {
            System.out.println("FAIL " + what);
            failures++;
        }
    }

    static String sha(byte[] b) throws Exception {
        StringBuilder s = new StringBuilder();
        for (byte x : MessageDigest.getInstance("SHA-256").digest(b)) s.append(String.format("%02x", x));
        return s.toString();
    }

    static byte[] block(int size, String name, int hash, int flag44, boolean grey, int alpha) {
        byte[] b = new byte[size * size * 4 + 144];
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) {
                int v = (x * 7 + y * 13 + ((x * y) >> 5)) & 0xff, i = (y * size + x) * 4;
                if (grey) {
                    b[i] = b[i + 1] = b[i + 2] = (byte) v;
                    b[i + 3] = (byte) alpha;
                } else {
                    b[i] = (byte) v;
                    b[i + 1] = (byte) ((v * 3) & 0xff);
                    b[i + 2] = (byte) ((x ^ y) & 0xff);
                    b[i + 3] = (byte) (255 - (v >> 1));
                }
            }
        int r = size * size * 4;
        byte[] n = name.getBytes(java.nio.charset.StandardCharsets.US_ASCII);
        System.arraycopy(n, 0, b, r, n.length);
        VinylConverter.put(b, r + 24, hash);
        b[r + 0x38] = (byte) size;
        b[r + 0x39] = (byte) (size >> 8);
        b[r + 0x3a] = (byte) size;
        b[r + 0x3b] = (byte) (size >> 8);
        VinylConverter.put(b, r + 0x44, flag44);
        for (int i = 0x48; i < 0x74; i++) b[r + i] = (byte) i;
        VinylConverter.put(b, r + 0x84, 0x15);
        return b;
    }

    static byte[] record(int flag) {
        byte[] r = new byte[172];
        for (int i = 0; i < 172; i++) r[i] = (byte) (i * 5 + flag);
        VinylConverter.put(r, 0x38, 0x02000200);
        VinylConverter.put(r, 0x7c, 0xb);
        VinylConverter.put(r, 0x30, 1024);
        return r;
    }

    static byte[] pack() {
        byte[] info = new byte[124], head = new byte[24];
        for (int i = 0; i < 124; i++) info[i] = (byte) i;
        for (int i = 0; i < 24; i++) head[i] = (byte) (i * 3);
        byte[] a = VinylConverter.chunk(0xb3310000, VinylConverter.chunk(0x33310001, info));
        byte[] b = VinylConverter.chunk(0xb3320000, VinylConverter.chunk(0x33320001, head));
        byte[] ab = new byte[a.length + b.length];
        System.arraycopy(a, 0, ab, 0, a.length);
        System.arraycopy(b, 0, ab, a.length, b.length);
        return VinylConverter.chunk(0xb3300000, ab);
    }

    public static void main(String[] args) throws Exception {
        byte[] lin = new byte[64 * 64];
        for (int i = 0; i < lin.length; i++) lin[i] = (byte) i;
        byte[] sw = VinylConverter.swizzle(lin, 64);
        check(sha(sw).equals("3045d4e4f67de2c63cc6700668af1dc96ce9f3544d9c8560b164d71f9097d1a5"), "swizzle = Python");
        check(Arrays.equals(VinylConverter.unswizzle(sw, 64), lin), "unswizzle round trip");
        check(sha(VinylConverter.convert(block(1024, "T_MASK", 0x1234, 0, true, 255), 512))
                .equals("b7b2a7e2484c96a5f455af92adbe58c19ae921df56c0e749f25ce6d22bf5d295"), "grey 1024->512 = Pillow");
        check(sha(VinylConverter.convert(block(512, "T_MASK", 0x1234, 0, true, 128), 256))
                .equals("f69f29e15f61017080de559ecfb24f57f6aa4a2d66a17a4c5ba865a5bae66fd9"), "grey 512->256 = Pillow");
        List<byte[]> blocks = List.of(block(1024, "TESTVINYL_MASK", 0x9abcdef0, 0, true, 255),
                block(512, "TESTVINYL_COL", 0x00001111, 7, true, 255));
        byte[] tpk = VinylConverter.build(blocks, pack(), record(1), record(2), "TESTCAR");
        check(tpk.length == 593280 && sha(tpk).equals("2dd37c66e9118daaeb0d2b2f1c426262f098ba4cc72d1aeddf8bb3cc53bc2d56"),
                "TPK = tools/vinyl_tpk.py");

        // independent read back: table rows sorted by hash, JDLZ through CarConverter, records from the templates
        byte[] table = VinylConverter.one(tpk, 0x33310003);
        check(table.length == 48, "two rows");
        check(VinylConverter.u32(table, 0) == 0x00001111 && VinylConverter.u32(table, 24) == 0x9abcdef0, "hash order");
        byte[][] t0 = VinylConverter.readBack(tpk, 0), t1 = VinylConverter.readBack(tpk, 1);
        check(t0[0][0x7c] == 0xb && VinylConverter.u32(t0[0], 0x38) == 0x02000200, "record format kept");
        check(t0[0][0x50] == 0x50, "PC record fields copied");
        check(VinylConverter.u32(t0[0], 0x24) == 0 && VinylConverter.u32(t1[0], 0x24) == 512 * 512 + 1024, "logical offsets");
        check((t1[0][0x40] & 0xff) == ((0x40 * 5 + 1) & 0xff), "mask uses the mask template");
        for (int r = 0; r < 2; r++) {
            int o = VinylConverter.u32(table, r * 24 + 4);
            check(o % 64 == 0 || r == 0, "data aligned");
            check((o & 127) == 0 || r != 0, "first data on 128");
        }

        // colour: fewer than 256 colours must be exact; more must stay close
        byte[] col = block(256, "C", 1, 1, false, 255);
        for (int i = 0; i < 256 * 256; i++) {  // 8 levels a channel, 64 colours at most after masking
            for (int c = 0; c < 3; c++) col[i * 4 + c] &= (byte) 0xC0;
            col[i * 4 + 3] = (byte) 0xff;
        }
        byte[] p8 = VinylConverter.convert(col, 256);
        byte[] idx = VinylConverter.unswizzle(Arrays.copyOf(p8, 256 * 256), 256);
        boolean exact = true;
        for (int i = 0; i < 256 * 256 && exact; i++) {
            int p = (idx[i] & 0xff) * 4 + 256 * 256;
            exact = p8[p] == col[i * 4] && p8[p + 1] == col[i * 4 + 1] && p8[p + 2] == col[i * 4 + 2] && p8[p + 3] == col[i * 4 + 3];
        }
        check(exact, "few colours exact");
        byte[] rich = block(512, "C", 1, 1, false, 0);
        byte[] q = VinylConverter.convert(rich, 512);
        long err = 0;
        byte[][] planes = new byte[4][512 * 512];
        for (int i = 0; i < 512 * 512; i++)
            for (int c = 0; c < 4; c++) planes[c][i] = rich[i * 4 + c];
        byte[] qi = VinylConverter.unswizzle(Arrays.copyOf(q, 512 * 512), 512);
        for (int i = 0; i < 512 * 512; i++)
            for (int c = 0; c < 4; c++) {
                int e = (planes[c][i] & 0xff) - (q[512 * 512 + (qi[i] & 0xff) * 4 + c] & 0xff);
                err += (long) e * e;
            }
        double rmse = Math.sqrt(err / (512.0 * 512 * 4));
        System.out.printf("median cut RMSE %.2f%n", rmse);
        check(rmse < 12, "rich colours close");

        // rejects
        boolean threw = false;
        try { VinylConverter.build(blocks, pack(), record(1), record(2), "bad car"); } catch (IllegalArgumentException e) { threw = true; }
        check(threw, "bad car id rejected");
        threw = false;
        try { VinylConverter.build(List.of(blocks.get(0), blocks.get(0)), pack(), record(1), record(2), "X"); } catch (IllegalArgumentException e) { threw = true; }
        check(threw, "duplicate hash rejected");
        threw = false;
        byte[] bad = block(256, "B", 1, 1, true, 255);
        VinylConverter.put(bad, bad.length - 144 + 0x84, 0x31);
        try { VinylConverter.convert(bad, 256); } catch (IllegalArgumentException e) { threw = true; }
        check(threw, "DXT block rejected");

        System.out.println(failures == 0 ? "VinylTest passed" : failures + " failures");
        if (failures != 0) System.exit(1);
    }
}
