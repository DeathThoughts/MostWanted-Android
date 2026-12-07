package com.racas.mostwanted;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

// SubtitlePacks on plain files: detection, install, update in place, a bad table left out, removal.
// javac -d out app/src/main/java/com/racas/mostwanted/SubtitlePacks.java tools/tests/SubtitlePackTest.java
// java -cp out com.racas.mostwanted.SubtitlePackTest
public final class SubtitlePackTest {
    private static int failed;

    private static void check(boolean ok, String what) {
        if (!ok) {
            failed++;
            System.out.println("FAIL " + what);
        }
    }

    private static File file(File dir, String name, String text) throws IOException {
        File f = new File(dir, name);
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), text.getBytes(StandardCharsets.UTF_8));
        return f;
    }

    private static String read(File f) throws IOException {
        return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
    }

    public static void main(String[] args) throws Exception {
        File tmp = Files.createTempDirectory("subpack").toFile();
        File spool = new File(tmp, "spool"), root = new File(tmp, "subtitles");
        String table = "#copspeech-ptbr v1 bank_size=8192\n#@256\tspeaker=central\n256\t900\t0|900|Unidade dois, c\u00e2mbio\n2304\t500\n";
        List<String> log = new ArrayList<>(), skipped = new ArrayList<>();

        check(SubtitlePacks.wanted("Pack/copspeech_ptbr.TSV") && SubtitlePacks.wanted("pack/subtitlepack.json")
                && !SubtitlePacks.wanted("car/GEOMETRY.BIN"), "wanted");

        Map<String, File> files = new LinkedHashMap<>();
        files.put("pack/copspeech_ptbr.tsv", file(spool, "0", table));
        files.put("pack/speakers.tsv", file(spool, "1", "mia\tMia\t#FF80AB\n"));
        files.put("pack/subtitlepack.json", file(spool, "2",
                "{\"id\": \"copspeech-ptbr\", \"name\": \"R\\u00e1dio PT-BR\", \"author\": \"x\", \"version\": \"1\", \"extra\": {\"a\": 1}}"));
        files.put("pack/bad.tsv", file(spool, "3", "#nis v1 bank_size=100\n500\t10\n"));  // offset past the bank
        check(SubtitlePacks.isPack(files), "isPack by json");
        Map<String, File> bare = new LinkedHashMap<>();
        bare.put("copspeech_ptbr.tsv", files.get("pack/copspeech_ptbr.tsv"));
        check(SubtitlePacks.isPack(bare), "isPack by a table's header");
        Map<String, File> other = new LinkedHashMap<>();
        other.put("notes.tsv", file(spool, "4", "a\tb\n"));
        check(!SubtitlePacks.isPack(other), "a tsv with no bank header is no pack");

        String shown = SubtitlePacks.install(root, files, "page", log::add, false, skipped);
        check("R\u00e1dio PT-BR 1".equals(shown), "name and version: " + shown);
        File dir = new File(root, "copspeech-ptbr");
        check(new File(dir, "copspeech_ptbr.tsv").isFile() && read(new File(dir, "copspeech_ptbr.tsv")).equals(table), "table copied whole");
        check(new File(dir, "speakers.tsv").isFile(), "speakers copied");
        check(!new File(dir, "bad.tsv").exists(), "bad table left out");
        check(log.stream().anyMatch(l -> l.startsWith("bad.tsv: ")), "bad table logged");
        List<SubtitlePacks.Kept> kept = SubtitlePacks.kept(root);
        check(kept.size() == 1 && kept.get(0).name.equals("R\u00e1dio PT-BR") && kept.get(0).version.equals("1") && kept.get(0).tables == 1, "kept");

        // an update: same id, new version and table; the old one goes whole
        String table2 = table.replace("c\u00e2mbio", "na escuta");
        Map<String, File> update = new LinkedHashMap<>();
        update.put("copspeech_ptbr.tsv", file(spool, "5", table2));
        update.put("subtitlepack.json", file(spool, "6", "{\"id\":\"copspeech-ptbr\",\"name\":\"R\u00e1dio PT-BR\",\"version\":2}"));
        check(SubtitlePacks.install(root, update, null, log::add, true, skipped) == null && skipped.size() == 1, "keepExisting skips");
        check("R\u00e1dio PT-BR 2".equals(SubtitlePacks.install(root, update, null, log::add, false, skipped)), "update");
        check(read(new File(dir, "copspeech_ptbr.tsv")).equals(table2), "updated table");
        check(!new File(dir, "speakers.tsv").exists(), "update replaces the whole folder");
        String[] left = root.list();
        check(left != null && left.length == 1, "no staging folders left");

        // no json: the page's name; one more pack, listed by name
        SubtitlePacks.install(root, bare, "Legendas NIS", log::add, false, skipped);
        kept = SubtitlePacks.kept(root);
        check(kept.size() == 2 && kept.get(1).id.equals("copspeech-ptbr") && kept.get(0).id.equals("Legendas NIS"), "two packs");

        Map<String, File> none = new LinkedHashMap<>();
        none.put("bad.tsv", files.get("pack/bad.tsv"));
        try {
            SubtitlePacks.install(root, none, "x", log::add, false, skipped);
            check(false, "a pack of bad tables throws");
        } catch (IOException e) {
            check(true, "");
        }
        check(SubtitlePacks.folder("../..").equals("_.._") || !SubtitlePacks.folder("../..").contains("/"), "no path in the folder");

        SubtitlePacks.uninstall(root, "copspeech-ptbr");
        check(SubtitlePacks.kept(root).size() == 1, "uninstall");
        SubtitlePacks.deleteTree(tmp);
        System.out.println(failed == 0 ? "SubtitlePackTest: all passed" : "SubtitlePackTest: " + failed + " failed");
        if (failed != 0) System.exit(1);
    }
}
