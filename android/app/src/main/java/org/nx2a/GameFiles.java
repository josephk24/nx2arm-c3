package org.nx2a;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.widget.Toast;
import android.system.Os;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** 玩家自备的插帧着色器 DLL：系统文件选择器导入，校验后发布到宿主的数据目录。
 *  与 nxnative/dm/android/java/org/nx2a/GameFiles.java（上游同步副本）的导入逻辑保持一致；
 *  差异只有四处：public、构造参数传入宿主数据目录、不按名加载宿主库、可选的导入成功回调
 * （App 层用它维护共享副本，导入逻辑本体不变）。 */
public final class GameFiles {
    /** 导入成功后的回调：发布的 DLL 已就位，App 层可做自己的事（如另存共享副本）。 */
    public interface OnImported { void onImported(File dll); }
    private static final int LOSSLESS_REQUEST = 0x4c53;
    private static final int MAX_DLL_BYTES = 32 * 1024 * 1024;
    private static native boolean validLossless(byte[] data);
    private static native void losslessImported();
    private static native boolean isChinese();
    private final Activity activity;
    private final File gameDir;   // App 启动游戏时指给宿主的数据目录，缺省退回活动的外部文件目录
    private final OnImported onImported;
    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private volatile boolean busy;

    public GameFiles(Activity activity) { this(activity, null, null); }

    public GameFiles(Activity activity, File gameDir) { this(activity, gameDir, null); }

    public GameFiles(Activity activity, File gameDir, OnImported onImported) {
        this.activity = activity;
        this.gameDir = gameDir;
        this.onImported = onImported;
    }

    private static String tr(String english, String chinese) {
        return isChinese() ? chinese : english;
    }

    public void openLossless() {
        activity.runOnUiThread(() -> {
            if (busy || activity.isFinishing() || activity.isDestroyed()) return;
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            intent.addCategory(Intent.CATEGORY_OPENABLE);
            intent.setType("*/*");
            try { busy = true; activity.startActivityForResult(intent, LOSSLESS_REQUEST); }
            catch (RuntimeException e) { busy = false; note(tr("No document picker is available.", "无法打开系统文件选择器。")); }
        });
    }

    public boolean result(int request, int code, Intent data) {
        if (request != LOSSLESS_REQUEST) return false;
        Uri uri = code == Activity.RESULT_OK && data != null ? data.getData() : null;
        if (uri == null) { busy = false; return true; }
        worker.execute(() -> importLossless(uri));
        return true;
    }

    private void importLossless(Uri uri) {
        File tmp = null;
        String message = tr("Unable to import Lossless.dll.", "无法导入 Lossless.dll。");
        try {
            File dir = gameDir != null ? gameDir : activity.getExternalFilesDir(null);
            if (dir == null) throw new IOException("no game files folder");
            tmp = File.createTempFile(".lossless-", ".tmp", dir);
            try (InputStream in = activity.getContentResolver().openInputStream(uri);
                 FileOutputStream out = new FileOutputStream(tmp)) {
                if (in == null) throw new IOException("unreadable document");
                byte[] buffer = new byte[65536]; int total = 0, count;
                while ((count = in.read(buffer)) != -1) {
                    if (Thread.currentThread().isInterrupted()) throw new IOException("cancelled");
                    if (count > MAX_DLL_BYTES - total) throw new IOException("DLL exceeds size limit");
                    out.write(buffer, 0, count); total += count;
                }
                out.getFD().sync();
            }
            if (!validLossless(Files.readAllBytes(tmp.toPath()))) {
                message = tr("This file is not a supported Lossless.dll.", "此文件不是受支持的 Lossless.dll。");
                throw new IOException("unsupported shader resources");
            }
            if (Thread.currentThread().isInterrupted()) throw new IOException("cancelled");
            // 同目录改名一次发布完整文件；失败时旧 DLL 保留。
            Os.rename(tmp.getAbsolutePath(), new File(dir, "Lossless.dll").getAbsolutePath());
            losslessImported();
            message = tr("Lossless.dll imported.", "已导入 Lossless.dll。");
            // 回调是 App 层的事（共享副本）：它失败不拖垮已经成功的导入。
            try { if (onImported != null) onImported.onImported(new File(dir, "Lossless.dll")); }
            catch (RuntimeException e) { android.util.Log.w("nx2a-files", "import callback failed", e); }
        } catch (SecurityException e) {
            message = tr("Cannot read this document. Select it again in the system picker.", "无法读取此文件。请在系统文件选择器中重新选择。");
            android.util.Log.w("nx2a-files", "Lossless.dll document access failed", e);
        } catch (LinkageError e) {
            message = tr("Lossless.dll validation is unavailable. Update the APK.", "无法验证 Lossless.dll。请更新 APK。");
            android.util.Log.w("nx2a-files", "Lossless.dll native bridge unavailable", e);
        } catch (Exception e) {
            android.util.Log.w("nx2a-files", "Lossless.dll import failed", e);
        } finally {
            if (tmp != null) tmp.delete();
            busy = false;
            note(message);
        }
    }

    private void note(String text) {
        activity.runOnUiThread(() -> {
            if (!activity.isFinishing() && !activity.isDestroyed()) Toast.makeText(activity, text, Toast.LENGTH_LONG).show();
        });
    }

    public void close() { worker.shutdownNow(); }
}
