package org.gtmodloader.sloppatcher.classic562;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Enumeration;
import java.util.List;
import java.util.Set;
import java.util.zip.*;

final class StandaloneApk {
    static final String GAME = "lib/arm64-v8a/libgrowtopia.so";
    static final String MOD = "lib/arm64-v8a/libclassic562.so";
    static final String BASE_DEX = "classes2.dex";
    static final String GAME_SHA =
            "ff2ed6a5d31fa6311e40fe9830ead8497ffbfd3fb57aa862057a35bce41da93e";

    private static void validateBase(ZipFile archive) throws IOException {
        if (archive.getEntry(BASE_DEX) == null || archive.getEntry("classes.dex") == null ||
                archive.getEntry("AndroidManifest.xml") == null ||
                archive.getEntry("assets/GameData/UI/WorldUI/WorldUI.rml") == null) {
            throw new IOException("Expected the Growtopia 5.62 base APK.");
        }
    }

    private static void projectHash(InputStream input, String expected) throws Exception {
        try (input) {
            var md = MessageDigest.getInstance("SHA-256");
            var bytes = new byte[65536];
            for (int read; (read = input.read(bytes)) != -1;) md.update(bytes, 0, read);
            var digest = new StringBuilder();
            for (byte value : md.digest()) digest.append(String.format("%02x", (int) value & 255));
            if (!expected.contentEquals(digest)) throw new IOException("Expected original 5.62 ARM64 library.");
        }
    }

    static void prepare(File input, File output, byte[] mod) throws Exception {
        prepare(List.of(input), List.of(output), mod, false,
                new CustomizeApk("", null));
    }

    static void prepare(List<File> sources, List<File> outputs, byte[] mod, boolean allowUpdate,
                        CustomizeApk customization) throws Exception {
        if (sources.isEmpty() || sources.size() != outputs.size()) throw new IOException("Incomplete APK set.");
        int arm64 = -1;
        int oldMod = -1;
        for (int i = 0; i < sources.size(); i++) {
            try (var archive = new ZipFile(sources.get(i))) {
                if (i == 0) validateBase(archive);
                if (archive.getEntry(GAME) != null) {
                    if (arm64 != -1) throw new IOException("Multiple APKs contain the ARM64 game library.");
                    projectHash(archive.getInputStream(archive.getEntry(GAME)), GAME_SHA);
                    arm64 = i;
                }
                if (archive.getEntry(MOD) != null) {
                    if (!allowUpdate || oldMod != -1) throw new IOException("Expected an original APK or one installed GrowSlop library.");
                    oldMod = i;
                }
            }
        }
        if (arm64 < 0) throw new IOException("The Growtopia 5.62 ARM64 game library was not found.");
        if (oldMod != -1 && oldMod != arm64) throw new IOException("The installed HUD library is in an unexpected APK.");
        final int iconId, roundIconId;
        try (var base = new ZipFile(sources.get(0))) {
            var manifest = CustomizeApk.readManifest(base);
            iconId = manifest.getIconResourceId();
            roundIconId = manifest.getRoundIconResourceId();
            if (oldMod != -1) {
                try (var dex = base.getInputStream(base.getEntry(BASE_DEX))) {
                    if (!LoadLibraryDex.hasLibrary(readBytes(dex, 32 * 1024 * 1024), "classic562")) {
                        throw new IOException("The installed HUD loader was not recognized.");
                    }
                }
            }
        }
        boolean iconApplied = false;
        for (int i = 0; i < sources.size(); i++) {
            try (var archive = new ZipFile(sources.get(i))) {
                var manifest = CustomizeApk.readManifest(archive);
                if (!CustomizeApk.ORIGINAL.equals(manifest.getPackageName())) {
                    throw new IOException("Expected the original Growtopia package ID in every APK.");
                }
                var iconPaths = customization.iconPaths(archive, iconId, roundIconId);
                iconApplied |= !iconPaths.isEmpty();
                writeApk(archive, outputs.get(i), i == 0 && oldMod == -1, i == arm64 ? mod : null,
                        customization.manifest(manifest, i == 0), iconPaths, customization.icon);
            }
        }
        if (customization.icon != null && !iconApplied) {
            throw new IOException("Could not find the 5.62 launcher icon in the APK set.");
        }
    }

    private static void writeApk(ZipFile archive, File output, boolean addLoader, byte[] mod,
                                 byte[] manifest, Set<String> iconPaths, byte[] icon) throws IOException {
        try (var bytes = new OffsetStream(new BufferedOutputStream(new FileOutputStream(output)));
             var result = new ZipOutputStream(bytes)) {
            Enumeration<? extends ZipEntry> entries = archive.entries();
            while (entries.hasMoreElements()) {
                var source = entries.nextElement();
                final String name = source.getName();
                if (name.matches("(?i)META-INF/(MANIFEST\\.MF|[^/]+\\.(SF|RSA|DSA|EC))") ||
                        name.equals("stamp-cert-sha256") || name.equals(MOD)) continue;
                try (var data = archive.getInputStream(source)) {
                    if (manifest != null && name.equals(CustomizeApk.MANIFEST)) {
                        writeReplacement(result, bytes, name, manifest, source.getMethod());
                    } else if (iconPaths.contains(name)) {
                        writeReplacement(result, bytes, name, icon, source.getMethod());
                    } else if (addLoader && name.equals(BASE_DEX)) {
                        writeReplacement(result, bytes, name,
                                LoadLibraryDex.addLibrary(readBytes(data, 32 * 1024 * 1024), "classic562"),
                                source.getMethod());
                    } else {
                        begin(result, bytes, name, source.getMethod(), source.getSize(), source.getCrc());
                        copy(data, result);
                        result.closeEntry();
                    }
                }
            }
            if (mod != null) writeReplacement(result, bytes, MOD, mod, ZipEntry.STORED);
        }
    }

    static void copy(InputStream source, OutputStream target) throws IOException {
        byte[] buffer = new byte[65536];
        for (int size; (size = source.read(buffer)) != -1;) {
            target.write(buffer, 0, size);
        }
    }

    static byte[] readBytes(InputStream source, int limit) throws IOException {
        var result = new ByteArrayOutputStream();
        byte[] buffer = new byte[65536];
        for (int size; (size = source.read(buffer)) != -1;) {
            if (size > limit - result.size()) throw new IOException("Input file exceeds its size limit.");
            result.write(buffer, 0, size);
        }
        return result.toByteArray();
    }

    private static void writeReplacement(ZipOutputStream out, OffsetStream bytes, String name,
                                         byte[] contents, int method) throws IOException {
        var crc = new CRC32();
        crc.update(contents);
        begin(out, bytes, name, method, contents.length, crc.getValue());
        out.write(contents);
        out.closeEntry();
    }

    private static void begin(ZipOutputStream out, OffsetStream bytes, String name, int method,
                              long size, long crc) throws IOException {
        var entry = new ZipEntry(name);
        entry.setTime(946684800000L);
        entry.setMethod(method);
        if (method == ZipEntry.STORED) {
            entry.setSize(size);
            entry.setCrc(crc);
            int alignment = name.startsWith("lib/") && name.endsWith(".so") ? 16384 : 4;
            long headerEnd = bytes.offset + 30 + name.getBytes(StandardCharsets.UTF_8).length;
            int padding = (int) ((alignment - headerEnd % alignment) % alignment);
            if (padding != 0) {
                // Android ZIP alignment field header plus its 16-bit alignment value.
                while (padding < 6) padding += alignment;
                byte[] field = new byte[padding];
                field[0] = 0x35;
                field[1] = (byte) 0xd9;
                field[2] = (byte) (padding - 4);
                field[3] = (byte) ((padding - 4) >> 8);
                field[4] = (byte) alignment;
                field[5] = (byte) (alignment >> 8);
                entry.setExtra(field);
            }
        }
        out.putNextEntry(entry);
    }

    private static final class OffsetStream extends FilterOutputStream {
        long offset;
        OffsetStream(OutputStream stream) { super(stream); }
        @Override public void write(int value) throws IOException {
            out.write(value);
            offset++;
        }
        @Override public void write(byte[] data, int position, int size) throws IOException {
            out.write(data, position, size);
            offset += size;
        }
    }
}
