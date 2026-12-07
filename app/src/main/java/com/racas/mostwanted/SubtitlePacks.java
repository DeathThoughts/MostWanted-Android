package com.racas.mostwanted;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.function.Consumer;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// Subtitle packs for the in-game speech subtitles (src/common/speech_subtitles.h): an archive the Mods Loader takes like
// a car or a texture pack, of transcript tables (*.tsv, "#<bank> v1 bank_size=<bytes>" first), an optional speakers.tsv
// (id \t name \t #RRGGBB) and an optional subtitlepack.json:
//   {"id": "copspeech-ptbr", "name": "Cop radio PT-BR", "author": "...", "version": "2026.12.07"}
// Each pack is a folder of its own in MostWanted/subtitles/<id>/, which the game reads when it starts, so a pack is
// updated by installing its newer archive: the same id takes the old one's place whole. Nothing is converted and no
// game file changes. No Android here, so that tools/tests/SubtitlePackTest.java runs with plain javac.
final class SubtitlePacks {
    static final String JSON = "subtitlepack.json", SPEAKERS = "speakers.tsv", TABLE = ".tsv";
    private static final Pattern HEADER = Pattern.compile("^#(\\S+) v1 bank_size=(\\d+)\\s*$");
    private static final long MAX_FILE = 64L << 20;  // the largest table is a few MB

    private SubtitlePacks() {}

    // the files of an archive kept for a pack (ModArchive)
    static boolean wanted(String path) {
        String p = path.toLowerCase(Locale.ROOT);
        return p.endsWith(TABLE) || p.equals(JSON) || p.endsWith("/" + JSON);
    }

    // whether the archive's files are a subtitle pack: its json, or a table with a bank header
    static boolean isPack(Map<String, File> files) {
        for (Map.Entry<String, File> e : files.entrySet()) {
            String p = e.getKey().toLowerCase(Locale.ROOT);
            if (p.equals(JSON) || p.endsWith("/" + JSON)) return true;
            if (p.endsWith(TABLE) && !base(p).equals(SPEAKERS) && header(e.getValue()) != null) return true;
        }
        return false;
    }

    // ---- what is installed

    static final class Kept {
        String id, name, author = "", version = "";
        int tables;
    }

    static List<Kept> kept(File root) {
        List<Kept> out = new ArrayList<>();
        File[] dirs = root.listFiles(f -> f.isDirectory() && !f.getName().startsWith("."));
        if (dirs == null) return out;
        Arrays.sort(dirs, (a, b) -> a.getName().compareTo(b.getName()));  // the order the game applies them in
        for (File d : dirs) {
            Kept k = new Kept();
            k.id = d.getName();
            k.name = k.id;
            try {
                Map<String, String> info = flatJson(new String(Files.readAllBytes(new File(d, JSON).toPath()), StandardCharsets.UTF_8));
                k.name = info.getOrDefault("name", k.id);
                k.author = info.getOrDefault("author", "");
                k.version = info.getOrDefault("version", "");
            } catch (IOException | RuntimeException e) {
                // no json: the folder's name
            }
            File[] t = d.listFiles(f -> f.isFile() && f.getName().toLowerCase(Locale.ROOT).endsWith(TABLE)
                    && !f.getName().equalsIgnoreCase(SPEAKERS));
            k.tables = t == null ? 0 : t.length;
            out.add(k);
        }
        return out;
    }

    static void uninstall(File root, String id) {
        deleteTree(new File(root, id));
    }

    // ---- installing

    // the archive's pack, into root/<id>; its name ("name v" + version when it has one). A table that would not parse
    // is left out with why in log, so a pack of bad tables goes nowhere rather than show wrong text
    static String install(File root, Map<String, File> files, String fallbackName, Consumer<String> log, boolean keepExisting,
                          List<String> skipped) throws IOException {
        Map<String, String> info = new LinkedHashMap<>();
        Map<String, File> tables = new LinkedHashMap<>();
        File speakers = null;
        for (Map.Entry<String, File> e : files.entrySet()) {
            String name = base(e.getKey());
            String low = name.toLowerCase(Locale.ROOT);
            if (low.equals(JSON)) {
                info = flatJson(new String(Files.readAllBytes(e.getValue().toPath()), StandardCharsets.UTF_8));
            } else if (low.equals(SPEAKERS)) {
                speakers = e.getValue();
            } else if (low.endsWith(TABLE)) {
                String why = checkTable(e.getValue());
                if (why != null) {
                    log.accept(name + ": " + why);
                    continue;
                }
                if (tables.containsKey(low)) log.accept(name + ": two in the archive, the later kept");
                tables.put(low, e.getValue());
            }
        }
        if (tables.isEmpty() && speakers == null) throw new IOException("no subtitle table in it");
        String name = info.getOrDefault("name", fallbackName == null || fallbackName.isEmpty() ? "Subtitles" : fallbackName);
        String id = folder(info.getOrDefault("id", name));
        String version = info.getOrDefault("version", "");
        String shown = version.isEmpty() ? name : name + " " + version;
        File dir = new File(root, id);
        if (keepExisting && dir.exists()) {
            skipped.add(shown);
            return null;
        }
        if (!root.isDirectory() && !root.mkdirs()) throw new IOException("cannot write to " + root);
        File work = new File(root, ".new_" + id);  // the game skips '.' folders: no half pack is read
        deleteTree(work);
        if (!work.mkdirs()) throw new IOException("cannot write to " + work);
        try {
            for (Map.Entry<String, File> t : tables.entrySet()) copy(t.getValue(), new File(work, t.getKey()));
            if (speakers != null) copy(speakers, new File(work, SPEAKERS));
            info.put("id", id);
            info.put("name", name);
            Files.write(new File(work, JSON).toPath(), toJson(info).getBytes(StandardCharsets.UTF_8));
            File old = new File(root, ".old_" + id);
            deleteTree(old);
            if (dir.exists() && !dir.renameTo(old)) throw new IOException("cannot replace " + dir);
            if (!work.renameTo(dir)) {
                old.renameTo(dir);
                throw new IOException("cannot write to " + dir);
            }
            deleteTree(old);
        } finally {
            deleteTree(work);
        }
        log.accept("subtitles: " + shown + ", " + tables.size() + " table(s)" + (speakers != null ? " and speakers" : ""));
        return shown;
    }

    // null when the table is one the game takes: its header, then rows of offset \t duration_ms \t start|end|text...
    // within the bank; the game rejects a whole table for one bad row, so the loader does too
    static String checkTable(File f) throws IOException {
        if (f.length() > MAX_FILE) return "over " + (MAX_FILE >> 20) + " MB";
        List<String> rows = Files.readAllLines(f.toPath(), StandardCharsets.UTF_8);
        long size = -1;
        int n = 0;
        for (String row : rows) {
            n++;
            if (row.startsWith("\uFEFF")) row = row.substring(1);
            if (row.endsWith("\r")) row = row.substring(0, row.length() - 1);
            if (size < 0) {
                Matcher m = HEADER.matcher(row);
                if (!m.matches()) return "no \"#<bank> v1 bank_size=<bytes>\" header";
                size = Long.parseLong(m.group(2));
                continue;
            }
            if (row.isEmpty() || row.startsWith("#")) continue;
            String[] c = row.split("\t", -1);
            try {
                if (c.length < 2 || Long.parseLong(c[0]) >= size || Long.parseLong(c[1]) < 0) return "line " + n + " is not offset, duration";
                for (int i = 2; i < c.length; i++) {
                    String[] s = c[i].split("\\|", 3);
                    if (s.length < 3 || Long.parseLong(s[1]) < Long.parseLong(s[0])) return "line " + n + ": segment not start|end|text";
                }
            } catch (NumberFormatException e) {
                return "line " + n + " is not offset, duration";
            }
        }
        return size < 0 ? "empty" : null;
    }

    static String header(File f) {
        try (java.io.BufferedReader r = Files.newBufferedReader(f.toPath(), StandardCharsets.UTF_8)) {
            String row = r.readLine();
            if (row == null) return null;
            if (row.startsWith("\uFEFF")) row = row.substring(1);
            Matcher m = HEADER.matcher(row.trim());
            return m.matches() ? m.group(1) : null;
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    // ---- small things

    static String folder(String name) {
        String s = name.replaceAll("[^A-Za-z0-9._ -]", "_").trim();
        while (s.startsWith(".")) s = s.substring(1);
        return s.isEmpty() ? "subtitles" : s;
    }

    private static String base(String path) {
        String p = path.replace('\\', '/');
        return p.substring(p.lastIndexOf('/') + 1);
    }

    private static void copy(File from, File to) throws IOException {
        Files.copy(from.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING);
    }

    static void deleteTree(File f) {
        File[] in = f.listFiles();
        if (in != null) for (File c : in) deleteTree(c);
        f.delete();
    }

    // the string (and number, as text) fields of a flat json object; nested values are skipped
    static Map<String, String> flatJson(String text) {
        Map<String, String> out = new LinkedHashMap<>();
        Matcher m = Pattern.compile("\"((?:[^\"\\\\]|\\\\.)*)\"\\s*:\\s*(\"((?:[^\"\\\\]|\\\\.)*)\"|-?[0-9][0-9.eE+-]*)").matcher(text);
        while (m.find()) out.put(unescape(m.group(1)), m.group(3) != null ? unescape(m.group(3)) : m.group(2));
        return out;
    }

    private static String unescape(String s) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c != '\\' || i + 1 >= s.length()) {
                b.append(c);
                continue;
            }
            char e = s.charAt(++i);
            switch (e) {
                case 'n': b.append('\n'); break;
                case 't': b.append('\t'); break;
                case 'u':
                    if (i + 4 < s.length()) {
                        b.append((char) Integer.parseInt(s.substring(i + 1, i + 5), 16));
                        i += 4;
                    }
                    break;
                default: b.append(e);
            }
        }
        return b.toString();
    }

    private static String toJson(Map<String, String> info) {
        StringBuilder b = new StringBuilder("{\n");
        int n = 0;
        for (Map.Entry<String, String> e : info.entrySet()) {
            b.append("  \"").append(escape(e.getKey())).append("\": \"").append(escape(e.getValue())).append('"');
            b.append(++n < info.size() ? ",\n" : "\n");
        }
        return b.append("}\n").toString();
    }

    private static String escape(String s) {
        return s.replace("\\", "\\\\").replace("\"", "\\\"").replace("\n", "\\n").replace("\t", "\\t");
    }
}
