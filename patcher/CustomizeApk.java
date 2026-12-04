package org.gtmodloader.sloppatcher.classic562;

import com.reandroid.arsc.chunk.TableBlock;
import com.reandroid.arsc.chunk.xml.AndroidManifestBlock;
import java.io.IOException;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.zip.ZipFile;

final class CustomizeApk {
    static final String ORIGINAL = "com.rtsoft.growtopia";
    static final String MANIFEST = "AndroidManifest.xml", RESOURCES = "resources.arsc";

    final String label;
    final byte[] icon;

    CustomizeApk(String label, byte[] icon) {
        this.label = label;
        this.icon = icon;
    }

    static AndroidManifestBlock readManifest(ZipFile apk) throws IOException {
        var entry = apk.getEntry(MANIFEST);
        if (entry == null) throw new IOException("APK manifest is missing.");
        var manifest = new AndroidManifestBlock();
        try (var input = apk.getInputStream(entry)) { manifest.readBytes(input); }
        return manifest;
    }

    byte[] manifest(AndroidManifestBlock manifest, boolean base) {
        if (!base || label.isEmpty()) return null;

        manifest.setApplicationLabel(label);
        var launcher = manifest.getMainActivity();
        if (launcher != null) {
            launcher.getOrCreateAndroidAttribute("label", 0x01010001).setValueAsString(label);
        }
        manifest.refreshFull();
        return manifest.getBytes();
    }

    Set<String> iconPaths(ZipFile apk, int iconId, int roundIconId) throws IOException {
        var entry = apk.getEntry(RESOURCES);
        if (entry == null || icon == null) return Set.of();

        var table = new TableBlock();
        try (var input = apk.getInputStream(entry)) { table.readBytes(input); }
        var icons = new LinkedHashSet<String>();
        gatherIconPaths(apk, table, iconId, icons);
        if (roundIconId != iconId) gatherIconPaths(apk, table, roundIconId, icons);
        return icons;
    }

    private static void gatherIconPaths(ZipFile apk, TableBlock table, int id, Set<String> icons) {
        if (id == 0) return;
        var values = table.getEntries(id);
        while (values.hasNext()) {
            String path = values.next().getValueAsString();
            if (path != null && path.startsWith("res/") && path.endsWith(".png") && apk.getEntry(path) != null) {
                icons.add(path);
            }
        }
    }
}
