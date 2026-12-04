package org.gtmodloader.sloppatcher.classic562;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.graphics.Bitmap;
import android.graphics.ImageDecoder;
import android.text.Editable;
import android.text.TextWatcher;
import android.os.Build;
import android.os.Bundle;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import com.android.apksig.ApkSigner;
import java.io.*;
import java.nio.file.Files;
import java.security.KeyPairGenerator;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

public final class ClassicPatcherActivity extends Activity {
    static final String GAME_PACKAGE = CustomizeApk.ORIGINAL;
    private static final String KEY_ALIAS = "growtopia-classic-562";
    private static final String STAGE_PREFS = "classic-install", STAGE_FILES = "staged-original-apks";
    private static final int SELECT_APK = 1, SELECT_MOD = 2, SAVE = 3, SELECT_ICON = 4;
    private Uri apk;
    private List<File> signedApks = List.of();
    private Uri mod, icon;
    private EditText outputName;
    private Button iconButton, resetIcon;
    private boolean customizationOpen;
    private TextView status, source;
    private Button prepare, save, install, advanced;
    private LinearLayout fileOptions;
    private boolean fileOptionsOpen;
    private boolean busy;

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null) {
            apk = saved.getParcelable("apk");
            mod = saved.getParcelable("mod");
            fileOptionsOpen = saved.getBoolean("fileOptionsOpen");
            customizationOpen = saved.getBoolean("customizationOpen");
            icon = saved.getParcelable("icon");
        }
        signedApks = saved == null || saved.getString(STAGE_FILES) == null
                ? stagedFiles(this, getSharedPreferences(STAGE_PREFS, MODE_PRIVATE).getString(STAGE_FILES, ""))
                : stagedFiles(this, saved.getString(STAGE_FILES));
        ScrollView scroll = new ScrollView(this);
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        int margin = (int) (20 * getResources().getDisplayMetrics().density);
        layout.setPadding(margin, margin, margin, margin);
        scroll.addView(layout);
        TextView title = new TextView(this);
        title.setText("GrowSlop 1.0 for Growtopia 5.62");
        title.setTextSize(25);
        layout.addView(title);
        source = new TextView(this);
        layout.addView(source);
        status = new TextView(this);
        status.setText(signedApks.isEmpty()
                ? "Choose libclassic562.so to begin."
                : "Patch ready. Tap Install patched APK.");
        layout.addView(status);
        addButton(layout, "Select .so", () -> pick(SELECT_MOD));
        addButton(layout, "Name and icon", () -> {
            customizationOpen = !customizationOpen;
            refresh();
        });
        outputName = new EditText(this);
        outputName.setSingleLine(true);
        outputName.setFilters(new android.text.InputFilter[]{new android.text.InputFilter.LengthFilter(40)});
        outputName.setText(saved == null ? "" : saved.getString("outputName", ""));
        layout.addView(outputName);
        iconButton = addButton(layout, "Choose game icon", () -> pick(SELECT_ICON));
        resetIcon = addButton(layout, "Use original game icon", () -> {
            icon = null;
            clearPreparedApk();
            show("Original game icon selected.");
        });
        prepare = addButton(layout, "Patch and install", () -> {
            String name = outputName.getText().toString().trim();
            Uri selectedIcon = icon;
            runWork(() -> {
                if (apk == null && !allowInstaller()) return;
                prepareApk(name, selectedIcon);
                if (apk == null) installApk();
            });
        });
        install = addButton(layout, "Install patched APK", () -> runWork(this::installApk));
        advanced = addButton(layout, "APK file options", () -> {
            fileOptionsOpen = !fileOptionsOpen;
            refresh();
        });
        fileOptions = new LinearLayout(this);
        fileOptions.setOrientation(LinearLayout.VERTICAL);
        layout.addView(fileOptions);
        addButton(fileOptions, "Choose a local APK", () -> pick(SELECT_APK));
        addButton(fileOptions, "Use installed Growtopia", () -> {
            apk = null;
            fileOptionsOpen = false;
            clearPreparedApk();
            show("The patcher will use the installed Growtopia 5.62.");
        });
        save = addButton(fileOptions, "Save patched APK", () -> {
            Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT)
                    .setType("application/vnd.android.package-archive");
            intent.putExtra(Intent.EXTRA_TITLE, "Growtopia-5.62-classic.apk");
            startActivityForResult(intent, SAVE);
        });
        setContentView(scroll);
        outputName.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence value, int start, int count, int after) {}
            @Override public void onTextChanged(CharSequence value, int start, int before, int count) {
                if (!signedApks.isEmpty()) {
                    clearPreparedApk();
                    show("App name changed. Patch again to apply it.");
                }
            }
            @Override public void afterTextChanged(Editable value) {}
        });
        refresh();
    }

    @Override protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putParcelable("apk", apk);
        state.putParcelable("mod", mod);
        state.putBoolean("fileOptionsOpen", fileOptionsOpen);
        state.putString(STAGE_FILES, stagedNames(signedApks));
        state.putBoolean("customizationOpen", customizationOpen);
        state.putString("outputName", outputName.getText().toString());
        state.putParcelable("icon", icon);
    }

    @Override protected void onResume() {
        super.onResume();
        for (File file : signedApks) {
            if (!file.isFile()) {
                clearPreparedApk();
                break;
            }
        }
        refresh();
    }

    private static String stagedNames(List<File> files) {
        var names = new ArrayList<String>();
        for (File file : files) names.add(file.getName());
        return String.join("\n", names);
    }

    private static List<File> stagedFiles(Context context, String names) {
        if (names.isEmpty()) return List.of();
        var files = new ArrayList<File>();
        for (String name : names.split("\n")) {
            if (!name.matches("classic-[0-9]+\\.apk")) return List.of();
            var file = new File(context.getCacheDir(), name);
            if (!file.isFile()) return List.of();
            files.add(file);
        }
        return Collections.unmodifiableList(files);
    }

    static void clearInstalledStage(Context context, String names) {
        for (File file : stagedFiles(context, names)) file.delete();
        var prefs = context.getSharedPreferences(STAGE_PREFS, MODE_PRIVATE);
        if (names.equals(prefs.getString(STAGE_FILES, ""))) prefs.edit().remove(STAGE_FILES).apply();
    }

    private Button addButton(LinearLayout layout, String label, Runnable action) {
        Button button = new Button(this);
        button.setText(label);
        button.setOnClickListener(view -> {
            if (!busy) action.run();
        });
        layout.addView(button);
        return button;
    }

    private void pick(int request) {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT).setType(request == SELECT_ICON ? "image/*" : "*/*");
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        startActivityForResult(intent, request);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        if (request == SELECT_APK) {
            apk = data.getData();
            fileOptionsOpen = true;
            rememberReadAccess(data);
            clearPreparedApk();
            show(mod == null ? "APK selected. Choose the HUD library." : "Ready to patch.");
        } else if (request == SELECT_MOD) {
            mod = data.getData();
            rememberReadAccess(data);
            clearPreparedApk();
            show("Library selected.");
        } else if (request == SELECT_ICON) {
            icon = data.getData();
            rememberReadAccess(data);
            clearPreparedApk();
            show("Custom icon selected.");
        } else if (request == SAVE) {
            runWork(() -> exportApk(data.getData()));
        }
    }

    private void rememberReadAccess(Intent data) {
        try {
            getContentResolver().takePersistableUriPermission(data.getData(), Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (SecurityException ignored) {
            // Some providers grant access only for the current activity.
        }
    }

    private void clearPreparedApk() {
        for (File file : signedApks) file.delete();
        signedApks = List.of();
        getSharedPreferences(STAGE_PREFS, MODE_PRIVATE).edit().remove(STAGE_FILES).apply();
    }

    private void refresh() {
        boolean sourceReady = apk != null;
        if (sourceReady) {
            source.setText("Source: selected APK file");
        } else {
            var installed = readInstalledGame();
            if (installed == null) {
                source.setText("Growtopia is not installed.");
            } else if (!"5.62".equals(installed.versionName)) {
                source.setText("Installed Growtopia " + installed.versionName + ". This patcher requires 5.62.");
            } else {
                source.setText("Source: installed Growtopia 5.62");
                sourceReady = true;
            }
        }
        outputName.setHint("Growtopia");
        int details = customizationOpen ? android.view.View.VISIBLE : android.view.View.GONE;
        outputName.setVisibility(details);
        iconButton.setVisibility(details);
        iconButton.setText(icon == null ? "Choose game icon" : "Change custom game icon");
        resetIcon.setVisibility(customizationOpen && icon != null ? android.view.View.VISIBLE : android.view.View.GONE);
        outputName.setEnabled(!busy);
        prepare.setText(apk == null ? "Patch and install" : "Patch APK");
        prepare.setEnabled(!busy && mod != null && sourceReady);
        advanced.setText(fileOptionsOpen ? "Hide APK file options" : "APK file options");
        fileOptions.setVisibility(fileOptionsOpen ? android.view.View.VISIBLE : android.view.View.GONE);
        save.setEnabled(!busy && apk != null && signedApks.size() == 1);
        install.setEnabled(!busy && !signedApks.isEmpty());
        install.setVisibility(signedApks.isEmpty() ? android.view.View.GONE : android.view.View.VISIBLE);
    }

    private void show(String message) {
        runOnUiThread(() -> {
            status.setText(message);
            refresh();
        });
    }

    private interface Work { void run() throws Exception; }

    private void runWork(Work work) {
        busy = true;
        refresh();
        new Thread(() -> {
            try {
                work.run();
            } catch (Exception e) {
                show(e.getMessage() == null ? e.toString() : e.getMessage());
            } finally {
                runOnUiThread(() -> {
                    busy = false;
                    refresh();
                });
            }
        }, "classic-apk-patcher").start();
    }

    private ApkSigner.SignerConfig signer() throws Exception {
        KeyStore keys = KeyStore.getInstance("AndroidKeyStore");
        keys.load(null);
        if (!keys.containsAlias(KEY_ALIAS)) {
            KeyPairGenerator generator = KeyPairGenerator.getInstance(
                    KeyProperties.KEY_ALGORITHM_RSA, "AndroidKeyStore");
            generator.initialize(new KeyGenParameterSpec.Builder(KEY_ALIAS,
                    KeyProperties.PURPOSE_SIGN | KeyProperties.PURPOSE_VERIFY)
                    .setKeySize(2048)
                    .setDigests(KeyProperties.DIGEST_SHA256, KeyProperties.DIGEST_SHA512)
                    .setSignaturePaddings(KeyProperties.SIGNATURE_PADDING_RSA_PKCS1,
                            KeyProperties.SIGNATURE_PADDING_RSA_PSS).build());
            generator.generateKeyPair();
        }
        return new ApkSigner.SignerConfig.Builder("Classic562",
                (PrivateKey) keys.getKey(KEY_ALIAS, null),
                List.of((X509Certificate) keys.getCertificate(KEY_ALIAS))).build();
    }

    private byte[] readIcon(Uri uri) throws IOException {
        if (uri == null) return null;
        var source = ImageDecoder.createSource(getContentResolver(), uri);
        Bitmap decoded = ImageDecoder.decodeBitmap(source, (decoder, info, ignored) -> {
            decoder.setAllocator(ImageDecoder.ALLOCATOR_SOFTWARE);
            int width = info.getSize().getWidth(), height = info.getSize().getHeight();
            double ratio = Math.min(1d, 512d / Math.max(width, height));
            decoder.setTargetSize(Math.max(1, (int) Math.round(width * ratio)),
                    Math.max(1, (int) Math.round(height * ratio)));
        });
        try {
            int side = Math.min(decoded.getWidth(), decoded.getHeight());
            Bitmap square = Bitmap.createBitmap(decoded, (decoded.getWidth() - side) / 2,
                    (decoded.getHeight() - side) / 2, side, side);
            try (var out = new ByteArrayOutputStream()) {
                if (!square.compress(Bitmap.CompressFormat.PNG, 100, out)) throw new IOException("Could not encode the selected icon.");
                return out.toByteArray();
            } finally {
                if (square != decoded) square.recycle();
            }
        } finally {
            decoded.recycle();
        }
    }

    private void prepareApk(String name, Uri selectedIcon) throws Exception {
        clearPreparedApk();
        show("Reading the HUD library…");
        byte[] library;
        try (InputStream input = getContentResolver().openInputStream(mod)) {
            if (input == null) throw new IOException("Could not open the HUD library.");
            library = StandaloneApk.readBytes(input, 8 * 1024 * 1024);
        }
        if (library.length < 64 || library[0] != 0x7f ||
                library[1] != 'E' || library[2] != 'L' || library[3] != 'F' ||
                library[4] != 2 || library[5] != 1 || library[18] != (byte) 183 ||
                library[19] != 0) throw new IOException("Select the 5.62 ARM64 HUD .so.");
        File original = null;
        var unsigned = new ArrayList<File>();
        var outputs = new ArrayList<File>();
        boolean prepared = false;
        try {
            List<File> sources;
            if (apk != null) {
                original = File.createTempFile("original-", ".apk", getCacheDir());
                show("Copying the original APK…");
                try (InputStream input = getContentResolver().openInputStream(apk);
                     var copy = new FileOutputStream(original)) {
                    if (input == null) throw new IOException("Could not open the original APK.");
                    StandaloneApk.copy(input, copy);
                }
                sources = List.of(original);
            } else {
                sources = installedApks();
            }
            for (File ignored : sources) {
                unsigned.add(File.createTempFile("unsigned-", ".apk", getCacheDir()));
                outputs.add(File.createTempFile("classic-", ".apk", getCacheDir()));
            }
            show("Adding the 5.62 HUD library…");
            var customization = new CustomizeApk(name, readIcon(selectedIcon));
            StandaloneApk.prepare(sources, unsigned, library, apk == null, customization);
            show("Signing the patched installation…");
            var signing = List.of(signer());
            for (int i = 0; i < outputs.size(); i++) {
                new ApkSigner.Builder(signing)
                        .setInputApk(unsigned.get(i))
                        .setOutputApk(outputs.get(i))
                        .setMinSdkVersion(30)
                        .setAlignmentPreserved(true)
                        .setV1SigningEnabled(false)
                        .setV2SigningEnabled(true)
                        .setV3SigningEnabled(false)
                        .build().sign();
            }
            signedApks = Collections.unmodifiableList(outputs);
            prepared = true;
            if (apk == null) {
                getSharedPreferences(STAGE_PREFS, MODE_PRIVATE).edit()
                        .putString(STAGE_FILES, stagedNames(signedApks)).apply();
            } else show("Patched APK ready. Save it or install it.");
        } finally {
            if (original != null) original.delete();
            for (File file : unsigned) file.delete();
            if (!prepared) for (File file : outputs) file.delete();
        }
    }

    private PackageInfo readInstalledGame() {
        return packageInfo(GAME_PACKAGE);
    }

    private PackageInfo packageInfo(String name) {
        try {
            return getPackageManager().getPackageInfo(name, 0);
        } catch (PackageManager.NameNotFoundException e) {
            return null;
        }
    }

    private List<File> installedApks() throws IOException {
        final PackageInfo info = readInstalledGame();
        if (info == null) throw new IOException("Install Growtopia 5.62 or choose an APK in APK file options.");
        if (!"5.62".equals(info.versionName)) {
            throw new IOException("The installed Growtopia is " + info.versionName + ". Select a 5.62 APK instead.");
        }
        var sources = new ArrayList<File>();
        sources.add(new File(info.applicationInfo.sourceDir));
        var splits = info.applicationInfo.splitSourceDirs;
        if (splits != null) for (String split : splits) sources.add(new File(split));
        return sources;
    }

    private void exportApk(Uri destination) throws IOException {
        try (OutputStream output = getContentResolver().openOutputStream(destination)) {
            if (output == null) throw new IOException("Could not open the save destination.");
            Files.copy(signedApks.get(0).toPath(), output);
        }
        show("Saved the patched APK.");
    }

    private boolean allowInstaller() {
        if (!getPackageManager().canRequestPackageInstalls()) {
            startActivity(new Intent(android.provider.Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                    Uri.parse("package:" + getPackageName())));
            show("Allow installations for this patcher, then return to GrowSlop.");
            return false;
        }
        return true;
    }

    private boolean hasDifferentInstalledSigner() throws Exception {
        try {
            var installed = getPackageManager().getPackageInfo(GAME_PACKAGE, PackageManager.GET_SIGNING_CERTIFICATES);
            var certificates = installed.signingInfo.getApkContentsSigners();
            var local = signer().getCertificates().get(0).getEncoded();
            return certificates.length != 1 || !MessageDigest.isEqual(certificates[0].toByteArray(), local);
        } catch (PackageManager.NameNotFoundException absent) {
            return false;
        }
    }

    private void installApk() throws Exception {
        if (!allowInstaller()) return;
        if (hasDifferentInstalledSigner()) {
            show("Patch ready. Uninstall the installed Growtopia app, then return here and tap Install patched APK. Uninstalling can erase its local data.");
            return;
        }
        PackageInstaller manager = getPackageManager().getPackageInstaller();
        var params = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setAppPackageName(GAME_PACKAGE);
        int id = manager.createSession(params);
        try (PackageInstaller.Session session = manager.openSession(id)) {
            for (int i = 0; i < signedApks.size(); i++) {
                File file = signedApks.get(i);
                try (OutputStream target = session.openWrite(i == 0 ? "base.apk" : "split_" + i + ".apk", 0, file.length())) {
                    Files.copy(file.toPath(), target);
                    session.fsync(target);
                }
            }
            Intent result = new Intent(this, InstallResult.class);
            if (apk == null) result.putExtra("staged", stagedNames(signedApks));
            // The installer adds its status extras. PendingIntents were mutable
            // by default before Android 12 introduced the explicit flag.
            int flags = Build.VERSION.SDK_INT >= Build.VERSION_CODES.S ? PendingIntent.FLAG_MUTABLE : 0;
            PendingIntent callback = PendingIntent.getBroadcast(this, id, result, flags);
            session.commit(callback.getIntentSender());
        } catch (Exception e) {
            manager.abandonSession(id);
            throw e;
        }
        show("Waiting for Android’s installer.");
    }
}
