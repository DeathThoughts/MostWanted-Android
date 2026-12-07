package com.racas.mostwanted;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * PC vinyls (A8R8G8B8, format 0x15, linear) to the Xbox's (P8 512x512 or 256x256, a 256 colour BGRA palette,
 * Morton swizzled) and the car's vinyl TPK. The Java twin of tools/vinyl_pixels.py and tools/vinyl_tpk.py: the
 * swizzle, the BOX resize, the grey path and the TPK layout are byte for byte the same (tools/tests/VinylTest.java
 * holds the Python's outputs); the colour path's quantizer is this file's own (Pillow's octree cannot be matched),
 * exact when the picture has 256 colours or fewer.
 *
 * Experimental: not yet called by the installer. Rendering on the Xbox build is not verified; check one car and one
 * vinyl in a race before wiring it into ModInstaller (CarConverter.build aliases VINYLS.BIN to the Gallardo's).
 */
final class VinylConverter {
    private VinylConverter() {}

    static final int PC_RECORD = 144, XBOX_RECORD = 172, FORMAT_A8R8G8B8 = 0x15;

    static int u32(byte[] b, int o) {
        return (b[o] & 0xff) | (b[o + 1] & 0xff) << 8 | (b[o + 2] & 0xff) << 16 | (b[o + 3] & 0xff) << 24;
    }

    static int u16(byte[] b, int o) {
        return (b[o] & 0xff) | (b[o + 1] & 0xff) << 8;
    }

    static void put(byte[] b, int o, int v) {
        b[o] = (byte) v;
        b[o + 1] = (byte) (v >>> 8);
        b[o + 2] = (byte) (v >>> 16);
        b[o + 3] = (byte) (v >>> 24);
    }

    // ---- swizzle

    static int morton(int x, int y, int bits) {
        int m = 0;
        for (int i = 0; i < bits; i++) m |= ((x >> i) & 1) << (2 * i) | ((y >> i) & 1) << (2 * i + 1);
        return m;
    }

    private static int bits(int size, int length) {
        if (size <= 0 || (size & (size - 1)) != 0 || length != size * size)
            throw new IllegalArgumentException("invalid square texture");
        return Integer.numberOfTrailingZeros(size);
    }

    static byte[] swizzle(byte[] linear, int size) {
        int bits = bits(size, linear.length);
        int[] xx = new int[size], yy = new int[size];
        for (int i = 0; i < size; i++) {
            xx[i] = morton(i, 0, bits);
            yy[i] = morton(0, i, bits);
        }
        byte[] dst = new byte[linear.length];
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) dst[xx[x] | yy[y]] = linear[y * size + x];
        return dst;
    }

    static byte[] unswizzle(byte[] data, int size) {
        int bits = bits(size, data.length);
        int[] xx = new int[size], yy = new int[size];
        for (int i = 0; i < size; i++) {
            xx[i] = morton(i, 0, bits);
            yy[i] = morton(0, i, bits);
        }
        byte[] dst = new byte[data.length];
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) dst[y * size + x] = data[xx[x] | yy[y]];
        return dst;
    }

    // ---- pixels

    /**
     * Pillow's BOX downscale of one 8 bit plane by a whole factor: a horizontal pass to 8 bits, then a vertical one,
     * each rounding half up (Resample.c, 22 bit fixed point coefficients of 1/factor).
     */
    static byte[] boxDown(byte[] src, int size, int target) {
        if (size == target) return src.clone();
        int f = size / target;
        if (f * target != size || f < 1) throw new IllegalArgumentException("not a whole factor");
        // the coefficient as Pillow computes it: normalized to its sum, then to 22 bits with rounding
        final int precision = 22;
        long k = (long) Math.floor((1.0 / f) * (1L << precision) + 0.5);
        long half = 1L << (precision - 1);
        byte[] h = new byte[size * target];
        for (int y = 0; y < size; y++)
            for (int x = 0; x < target; x++) {
                long ss = half;
                for (int i = 0; i < f; i++) ss += (src[y * size + x * f + i] & 0xff) * k;
                h[y * target + x] = (byte) clip8(ss >> precision);
            }
        byte[] out = new byte[target * target];
        for (int y = 0; y < target; y++)
            for (int x = 0; x < target; x++) {
                long ss = half;
                for (int i = 0; i < f; i++) ss += (h[(y * f + i) * target + x] & 0xff) * k;
                out[y * target + x] = (byte) clip8(ss >> precision);
            }
        return out;
    }

    private static int clip8(long v) {
        return v < 0 ? 0 : v > 255 ? 255 : (int) v;
    }

    /** A decompressed PC vinyl block (pixels, then its 144 byte record) to swizzled indices and a BGRA palette. */
    static byte[] convert(byte[] block, int target) {
        if (block.length < PC_RECORD || (target != 256 && target != 512))
            throw new IllegalArgumentException("invalid input");
        int rec = block.length - PC_RECORD;
        int w = u16(block, rec + 0x38), h = u16(block, rec + 0x3a), fmt = u32(block, rec + 0x84);
        if (w != h || (w != 256 && w != 512 && w != 1024 && w != 2048) || fmt != FORMAT_A8R8G8B8
                || (long) w * h * 4 > rec)
            throw new IllegalArgumentException("not a supported PC A8R8G8B8 vinyl");
        int n = w * h;
        byte[][] planes = new byte[4][n];  // R, G, B, A
        for (int i = 0; i < n; i++) {
            planes[2][i] = block[i * 4];      // B
            planes[1][i] = block[i * 4 + 1];  // G
            planes[0][i] = block[i * 4 + 2];  // R
            planes[3][i] = block[i * 4 + 3];  // A
        }
        // each channel on its own, so that a mask's values survive
        for (int c = 0; c < 4; c++) planes[c] = boxDown(planes[c], w, target);
        int m = target * target;
        byte[] indices = new byte[m];
        byte[] palette = new byte[1024];
        boolean grey = Arrays.equals(planes[0], planes[1]) && Arrays.equals(planes[1], planes[2]);
        int a0 = planes[3][0];
        boolean flat = true;
        for (int i = 1; i < m && flat; i++) flat = planes[3][i] == a0;
        if (grey && flat) {
            System.arraycopy(planes[0], 0, indices, 0, m);
            for (int c = 0; c < 256; c++) {
                palette[c * 4] = (byte) c;
                palette[c * 4 + 1] = (byte) c;
                palette[c * 4 + 2] = (byte) c;
                palette[c * 4 + 3] = (byte) a0;
            }
        } else {
            int[] argb = new int[m];
            for (int i = 0; i < m; i++)
                argb[i] = (planes[3][i] & 0xff) << 24 | (planes[0][i] & 0xff) << 16 | (planes[1][i] & 0xff) << 8
                        | (planes[2][i] & 0xff);
            int[] pal = quantize(argb, indices);
            for (int c = 0; c < pal.length; c++) {
                palette[c * 4] = (byte) pal[c];              // B
                palette[c * 4 + 1] = (byte) (pal[c] >> 8);   // G
                palette[c * 4 + 2] = (byte) (pal[c] >> 16);  // R
                palette[c * 4 + 3] = (byte) (pal[c] >>> 24); // A
            }
        }
        byte[] out = new byte[m + 1024];
        System.arraycopy(swizzle(indices, target), 0, out, 0, m);
        System.arraycopy(palette, 0, out, m, 1024);
        return out;
    }

    /**
     * 256 colours at most, deterministic: the picture's own colours when it has that few, else a median cut over
     * ARGB (the box with the widest channel range split at its pixel median) and each pixel to its nearest entry.
     */
    static int[] quantize(int[] argb, byte[] indices) {
        Map<Integer, Integer> seen = new HashMap<>();
        for (int c : argb) {
            if (!seen.containsKey(c)) {
                if (seen.size() == 256) {
                    seen = null;
                    break;
                }
                seen.put(c, seen.size());
            }
        }
        if (seen != null) {
            int[] pal = new int[seen.size()];
            for (Map.Entry<Integer, Integer> e : seen.entrySet()) pal[e.getValue()] = e.getKey();
            for (int i = 0; i < argb.length; i++) indices[i] = (byte) (int) seen.get(argb[i]);
            return pal;
        }
        int[] px = argb.clone();
        List<int[]> boxes = new ArrayList<>();  // {from, to}
        boxes.add(new int[] {0, px.length});
        while (boxes.size() < 256) {
            int best = -1, bestRange = 0, bestShift = 0;
            for (int b = 0; b < boxes.size(); b++) {
                int[] box = boxes.get(b);
                if (box[1] - box[0] < 2) continue;
                for (int shift = 0; shift < 32; shift += 8) {
                    int lo = 255, hi = 0;
                    for (int i = box[0]; i < box[1]; i++) {
                        int v = (px[i] >>> shift) & 0xff;
                        lo = Math.min(lo, v);
                        hi = Math.max(hi, v);
                    }
                    if (hi - lo > bestRange) {
                        bestRange = hi - lo;
                        best = b;
                        bestShift = shift;
                    }
                }
            }
            if (best < 0) break;
            int[] box = boxes.get(best);
            final int shift = bestShift;
            Integer[] part = new Integer[box[1] - box[0]];
            for (int i = 0; i < part.length; i++) part[i] = px[box[0] + i];
            Arrays.sort(part, (x, y) -> Integer.compare((x >>> shift) & 0xff, (y >>> shift) & 0xff));
            for (int i = 0; i < part.length; i++) px[box[0] + i] = part[i];
            int mid = box[0] + part.length / 2;
            // keep equal values together so that a box never splits one colour
            int split = mid;
            int v = (px[mid] >>> shift) & 0xff;
            while (split > box[0] && ((px[split - 1] >>> shift) & 0xff) == v) split--;
            if (split == box[0]) {
                split = mid;
                while (split < box[1] && ((px[split] >>> shift) & 0xff) == v) split++;
            }
            if (split == box[0] || split == box[1]) break;
            boxes.set(best, new int[] {box[0], split});
            boxes.add(new int[] {split, box[1]});
        }
        int[] pal = new int[boxes.size()];
        for (int b = 0; b < boxes.size(); b++) {
            int[] box = boxes.get(b);
            long[] sum = new long[4];
            for (int i = box[0]; i < box[1]; i++)
                for (int c = 0; c < 4; c++) sum[c] += (px[i] >>> (c * 8)) & 0xff;
            int n = box[1] - box[0], col = 0;
            for (int c = 0; c < 4; c++) col |= (int) ((sum[c] + n / 2) / n) << (c * 8);
            pal[b] = col;
        }
        Map<Integer, Integer> nearest = new HashMap<>();
        for (int i = 0; i < argb.length; i++) {
            Integer hit = nearest.get(argb[i]);
            if (hit == null) {
                int c = argb[i], bi = 0;
                long bd = Long.MAX_VALUE;
                for (int p = 0; p < pal.length; p++) {
                    long d = 0;
                    for (int s = 0; s < 32; s += 8) {
                        int e = ((c >>> s) & 0xff) - ((pal[p] >>> s) & 0xff);
                        d += (long) e * e;
                    }
                    if (d < bd) {
                        bd = d;
                        bi = p;
                    }
                }
                hit = bi;
                nearest.put(c, hit);
            }
            indices[i] = (byte) (int) hit;
        }
        return pal;
    }

    // ---- TPK

    static byte[] chunk(int id, byte[] data) {
        byte[] out = new byte[8 + data.length];
        put(out, 0, id);
        put(out, 4, data.length);
        System.arraycopy(data, 0, out, 8, data.length);
        return out;
    }

    static int align(int n, int a) {
        return (n + a - 1) & -a;
    }

    /** Every chunk {id, payload offset, length}, depth first; bit 31 of an id marks a container. Strict bounds. */
    static List<int[]> walk(byte[] b, int start, int end) {
        List<int[]> out = new ArrayList<>();
        while (start < end) {
            if (start + 8 > end) throw new IllegalArgumentException("truncated chunk header");
            int k = u32(b, start);
            long n = u32(b, start + 4) & 0xffffffffL;
            long stop = start + 8L + n;
            if (stop > end) throw new IllegalArgumentException("chunk outside parent");
            out.add(new int[] {k, start + 8, (int) n});
            if ((k & 0x80000000) != 0) out.addAll(walk(b, start + 8, (int) stop));
            start = (int) stop;
        }
        return out;
    }

    static byte[] one(byte[] b, int id) {
        int[] hit = null;
        int count = 0;
        for (int[] c : walk(b, 0, b.length))
            if (c[0] == id) {
                hit = c;
                count++;
            }
        if (count != 1) throw new IllegalArgumentException(String.format("expected one chunk %08x", id));
        return Arrays.copyOfRange(b, hit[1], hit[1] + hit[2]);
    }

    static int bhash(byte[] s) {
        int h = -1;
        for (byte c : s) h = h * 33 + (c & 0xff);
        return h;
    }

    /** JDLZ with literals alone (CarConverter.jdlzDecode reads it), as tools/vinyl_tpk.py writes for validation. */
    static byte[] jdlzLiterals(byte[] raw) {
        ByteArrayOutputStream out = new ByteArrayOutputStream(raw.length + raw.length / 8 + 32);
        byte[] head = {'J', 'D', 'L', 'Z', 2, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        put(head, 8, raw.length);
        out.write(head, 0, 16);
        for (int i = 0; i < raw.length; i += 8) {
            out.write(0);
            if (i == 0) out.write(0);
            out.write(raw, i, Math.min(8, raw.length - i));
        }
        if (raw.length % 8 == 0) out.write(0);
        byte[] b = out.toByteArray();
        put(b, 12, b.length);
        return b;
    }

    private static boolean validCar(String car) {
        if (car == null || car.isEmpty() || car.length() > 15) return false;
        for (char c : car.toCharArray())
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
        return true;
    }

    private static byte[] cat(byte[]... parts) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        for (byte[] p : parts) o.write(p, 0, p.length);
        return o.toByteArray();
    }

    private static final class Row {
        final int hash;
        final byte[] rec, pixels;
        final boolean mask;

        Row(int hash, byte[] rec, byte[] pixels, boolean mask) {
            this.hash = hash;
            this.rec = rec;
            this.pixels = pixels;
            this.mask = mask;
        }
    }

    /**
     * The car's vinyl pack from decompressed PC vinyl blocks, the header chunks of a real Xbox vinyl pack and two of
     * its P8 records (a mask's and a colour's) as templates. Same layout as tools/vinyl_tpk.py build().
     */
    static byte[] build(List<byte[]> pcBlocks, byte[] xboxPack, byte[] maskRecord, byte[] colorRecord, String car) {
        if (!validCar(car)) throw new IllegalArgumentException("invalid internal car ID");
        byte[] info = one(xboxPack, 0x33310001), head = one(xboxPack, 0x33320001);
        if (info.length != 124 || head.length != 24) throw new IllegalArgumentException("unexpected Xbox pack header");
        byte[] path = ("Vehicles\\Cars\\MW\\" + car + "\\" + car + "_vinyls.tpk").getBytes(StandardCharsets.US_ASCII);
        if (path.length >= 64) throw new IllegalArgumentException("pack path too long");
        Arrays.fill(info, 0x20, 0x60, (byte) 0);
        System.arraycopy(path, 0, info, 0x20, path.length);
        put(info, 0x60, bhash(path));
        put(head, 12, bhash(path));
        if (maskRecord.length < XBOX_RECORD || colorRecord.length < XBOX_RECORD)
            throw new IllegalArgumentException("unexpected P8 template record");
        byte[][] templates = {Arrays.copyOfRange(maskRecord, maskRecord.length - XBOX_RECORD, maskRecord.length),
                Arrays.copyOfRange(colorRecord, colorRecord.length - XBOX_RECORD, colorRecord.length)};
        for (byte[] rec : templates)
            if (u32(rec, 0x38) != 0x02000200 || u32(rec, 0x7c) != 0xb || u32(rec, 0x30) != 1024)
                throw new IllegalArgumentException("unexpected P8 template record");
        List<Row> rows = new ArrayList<>();
        Set<Integer> hashes = new HashSet<>();
        for (byte[] raw : pcBlocks) {
            if (raw.length < PC_RECORD) throw new IllegalArgumentException("short PC block");
            byte[] rec = Arrays.copyOfRange(raw, raw.length - PC_RECORD, raw.length);
            if (u32(rec, 0x84) != FORMAT_A8R8G8B8) throw new IllegalArgumentException("unsupported PC format");
            int h = u32(rec, 24);
            int nameEnd = 24;
            while (nameEnd > 0 && rec[nameEnd - 1] == 0) nameEnd--;
            String name = new String(rec, 0, nameEnd, StandardCharsets.ISO_8859_1);
            boolean mask = name.endsWith("MASK") || u32(rec, 0x44) == 0;
            if (!hashes.add(h)) throw new IllegalArgumentException("empty or duplicate texture hashes");
            rows.add(new Row(h, rec, convert(raw, 512), mask));
        }
        if (rows.isEmpty()) throw new IllegalArgumentException("empty or duplicate texture hashes");
        rows.sort((a, b) -> Long.compare(a.hash & 0xffffffffL, b.hash & 0xffffffffL));
        byte[] hashList = new byte[rows.size() * 8];
        for (int i = 0; i < rows.size(); i++) put(hashList, i * 8, rows.get(i).hash);

        byte[][] hdr = headers(info, hashList, head, new byte[rows.size() * 24]);
        int dataStart = 8 + hdr[0].length + 8 + hdr[1].length + 8;
        ByteArrayOutputStream data = new ByteArrayOutputStream();
        for (int i = align(dataStart, 128) - dataStart; i > 0; i--) data.write(0x11);
        byte[] table = new byte[rows.size() * 24];
        int logical = 0;
        for (int r = 0; r < rows.size(); r++) {
            Row row = rows.get(r);
            byte[] rec = templates[row.mask ? 0 : 1].clone();
            System.arraycopy(row.rec, 0, rec, 0, 28);
            System.arraycopy(row.rec, 0x44, rec, 0x44, 0x74 - 0x44);
            put(rec, 0x24, logical);
            put(rec, 0x28, logical + 512 * 512);
            put(rec, 0x2c, 512 * 512);
            put(rec, 0x30, 1024);
            put(rec, 0x34, 512 * 512);
            byte[] raw = cat(row.pixels, new byte[12], rec);
            byte[] enc = jdlzLiterals(raw);
            int at = dataStart + data.size();
            int[] t = {row.hash, at, enc.length, raw.length, 256, 0};
            for (int i = 0; i < 6; i++) put(table, r * 24 + i * 4, t[i]);
            data.write(enc, 0, enc.length);
            for (int i = align(dataStart + data.size(), 64) - (dataStart + data.size()); i > 0; i--) data.write(0);
            logical += 512 * 512 + 1024;
        }
        hdr = headers(info, hashList, head, table);
        byte[] out = chunk(0xb3300000, cat(hdr[0], chunk(0xb3320000, cat(hdr[1], chunk(0x33320002, data.toByteArray())))));
        if (!Arrays.equals(one(out, 0x33310003), table)) throw new IllegalStateException("table round trip");
        return out;
    }

    private static byte[][] headers(byte[] info, byte[] hashes, byte[] head, byte[] table) {
        byte[] x = cat(chunk(0x33310001, info), chunk(0x33310002, hashes), chunk(0x33310003, table));
        byte[] first = cat(chunk(0, new byte[48]), chunk(0xb3310000, x));
        int pad = align(8 + first.length + 8, 128) - (8 + first.length + 8);
        first = cat(first, chunk(0, new byte[pad]));
        byte[] second = cat(chunk(0x33320001, head), chunk(0, new byte[80]));
        return new byte[][] {first, second};
    }

    /** One texture of a built pack back to its record and P8 data, through the table and CarConverter's JDLZ. */
    static byte[][] readBack(byte[] pack, int index) {
        byte[] table = one(pack, 0x33310003);
        int o = u32(table, index * 24 + 4), cs = u32(table, index * 24 + 8), us = u32(table, index * 24 + 12);
        byte[] raw = CarConverter.jdlzDecode(Arrays.copyOfRange(pack, o, o + cs));
        if (raw.length != us) throw new IllegalArgumentException("size");
        return new byte[][] {Arrays.copyOfRange(raw, raw.length - XBOX_RECORD, raw.length),
                Arrays.copyOfRange(raw, 0, 512 * 512 + 1024)};
    }
}
