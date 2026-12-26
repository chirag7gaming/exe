package com.fishgang.exeengine;

import android.app.*;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.*;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.view.*;
import android.widget.*;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

public class MainActivity extends Activity {
    private final String[] modes = {"allow", "ask", "block"};
    private int mode = 0;
    private Process proc;
    private AlertDialog dialog;
    private TextView out;
    private ScrollView scroll;
    private GridLayout programs;
    private LinearLayout window;
    private TextView title;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        LinearLayout root = box(LinearLayout.VERTICAL);
        FrameLayout desk = new FrameLayout(this);
        desk.setBackground(new Wallpaper());
        programs = new GridLayout(this);
        programs.setColumnCount(Math.max(3, getResources().getConfiguration().screenWidthDp / 96));
        ScrollView icons = new ScrollView(this);
        icons.addView(programs);
        desk.addView(icons);

        window = box(LinearLayout.VERTICAL);
        window.setBackground(fill(0xFFECE9D8, 0xFFECE9D8, 0xFF0A55DD, 8));
        window.setPadding(dp(3), dp(3), dp(3), dp(3));
        LinearLayout titleBar = box(LinearLayout.HORIZONTAL);
        titleBar.setBackground(fill(0xFF2F8CFF, 0xFF0046C8, 0, 6));
        titleBar.setGravity(Gravity.CENTER_VERTICAL);
        title = new TextView(this);
        title.setText("Console");
        title.setTextColor(Color.WHITE);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setPadding(dp(8), 0, 0, 0);
        titleBar.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
        key(titleBar, "_", 0xFF5A9BFF, 0xFF1C5FD6, v -> window.setVisibility(View.GONE));
        key(titleBar, "X", 0xFFF08060, 0xFFC0341D, v -> { kill(); window.setVisibility(View.GONE); });
        window.addView(titleBar);

        out = new TextView(this);
        out.setTypeface(Typeface.MONOSPACE);
        out.setTextColor(0xFFE0E0E0);
        out.setPadding(dp(6), dp(6), dp(6), dp(6));
        out.setText("Ready (XP build)\n");
        scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.BLACK);
        scroll.addView(out);
        window.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));

        LinearLayout row = box(LinearLayout.HORIZONTAL);
        EditText in = new EditText(this);
        in.setSingleLine();
        in.setTextColor(Color.BLACK);
        in.setBackground(fill(Color.WHITE, Color.WHITE, 0xFF7F9DB9, 0));
        in.setPadding(dp(6), dp(6), dp(6), dp(6));
        row.addView(in, new LinearLayout.LayoutParams(0, -2, 1));
        TextView sendKey = key(row, "Send", Color.WHITE, 0xFFD6D2C2, v -> {
            if (proc == null || !proc.isAlive()) return;
            String text = in.getText().toString();
            log(text + "\n");
            send(text + "\r\n");
            in.setText("");
        });
        sendKey.setTextColor(Color.BLACK);
        window.addView(row);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(-1, -1);
        lp.setMargins(dp(10), dp(10), dp(10), dp(10));
        desk.addView(window, lp);
        window.setVisibility(View.GONE);
        root.addView(desk, new LinearLayout.LayoutParams(-1, 0, 1));

        LinearLayout bar = box(LinearLayout.HORIZONTAL);
        bar.setBackground(fill(0xFF3A8CF5, 0xFF1C4FC4, 0, 0));
        bar.setGravity(Gravity.CENTER_VERTICAL);
        key(bar, "console", 0xFF5CC45C, 0xFF2E8B2E, v ->
            window.setVisibility(window.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE));
        key(bar, "Kill", 0xFF5A9BFF, 0xFF1C5FD6, v -> kill());
        key(bar, "Clear", 0xFF5A9BFF, 0xFF1C5FD6, v -> out.setText(""));
        key(bar, "Files: allow", 0xFF5A9BFF, 0xFF1C5FD6, v -> {
            mode = (mode + 1) % 3;
            ((TextView) v).setText("Files: " + modes[mode]);
        });
        bar.addView(new View(this), new LinearLayout.LayoutParams(0, 1, 1));
        TextClock clock = new TextClock(this);
        clock.setTextColor(Color.WHITE);
        clock.setPadding(dp(8), 0, dp(8), 0);
        bar.addView(clock);
        root.addView(bar);
        setContentView(root);
        refresh();
    }

    private LinearLayout box(int orientation) {
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(orientation);
        return l;
    }

    private int dp(int v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable fill(int top, int bottom, int edge, int radius) {
        GradientDrawable g = new GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM, new int[]{top, bottom});
        g.setCornerRadius(dp(radius));
        if (edge != 0) g.setStroke(dp(2), edge);
        return g;
    }

    private TextView key(LinearLayout parent, String text, int top, int bottom, View.OnClickListener click) {
        TextView k = new TextView(this);
        k.setText(text);
        k.setTextColor(Color.WHITE);
        k.setGravity(Gravity.CENTER);
        k.setMinWidth(dp(36));
        k.setPadding(dp(10), dp(7), dp(10), dp(7));
        k.setBackground(fill(top, bottom, 0x66FFFFFF, 4));
        k.setOnClickListener(click);
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(-2, -2);
        p.setMargins(dp(2), dp(3), dp(2), dp(3));
        parent.addView(k, p);
        return k;
    }

    private void icon(String name, boolean add, View.OnClickListener click) {
        TextView t = new TextView(this);
        Picture picture = new Picture(add);
        picture.setBounds(0, 0, dp(48), dp(48));
        t.setCompoundDrawables(null, picture, null, null);
        t.setText(name);
        t.setTextColor(Color.WHITE);
        t.setShadowLayer(3, 1, 1, Color.BLACK);
        t.setGravity(Gravity.CENTER_HORIZONTAL);
        t.setMaxLines(2);
        t.setPadding(dp(4), dp(10), dp(4), dp(6));
        t.setOnClickListener(click);
        GridLayout.LayoutParams p = new GridLayout.LayoutParams();
        p.width = dp(92);
        programs.addView(t, p);
    }

    private File apps() {
        File d = new File(getFilesDir(), "apps");
        d.mkdirs();
        return d;
    }

    private void refresh() {
        programs.removeAllViews();
        icon("Import", true, v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, 1);
        });
        File[] files = apps().listFiles();
        if (files == null) return;
        Arrays.sort(files);
        for (File f : files) icon(f.getName(), false, v -> run(f));
    }

    @Override protected void onActivityResult(int req, int result, Intent data) {
        if (req != 1 || result != RESULT_OK || data == null) return;
        Uri uri = data.getData();
        String name = "program.exe";
        try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                String n = c.getString(c.getColumnIndexOrThrow(OpenableColumns.DISPLAY_NAME));
                if (n != null) name = new File(n).getName();
            }
        }
        if (!name.toLowerCase().endsWith(".exe")) {
            log("Only .exe files can be imported.\n");
            return;
        }
        try (InputStream from = getContentResolver().openInputStream(uri);
             OutputStream to = new FileOutputStream(new File(apps(), name))) {
            byte[] b = new byte[8192];
            for (int n; (n = from.read(b)) > 0; ) to.write(b, 0, n);
        } catch (IOException e) {
            log("Import failed: " + e.getMessage() + "\n");
            return;
        }
        refresh();
        run(new File(apps(), name));          // run right after import
    }

    private void run(File exe) {
        if (proc != null && proc.isAlive()) {
            log("A program is already running. Tap Kill first.\n");
            return;
        }
        window.setVisibility(View.VISIBLE);
        title.setText(exe.getName() + " - Console");
        log("\n> " + exe.getName() + "\n");
        ProcessBuilder pb = new ProcessBuilder(
                getApplicationInfo().nativeLibraryDir + "/libengine.so",
                "--files=" + modes[mode], exe.getAbsolutePath());
        pb.directory(getFilesDir());
        pb.environment().put("EXE_UI", "1");
        try {
            proc = pb.start();
        } catch (IOException e) {
            log("Could not start: " + e.getMessage() + "\n");
            return;
        }
        Process p = proc;
        log("[engine started]\n");
        new Thread(() -> {
            try { post(p, "[exit " + p.waitFor() + "]\n"); }
            catch (InterruptedException ignored) { }
        }).start();
        new Thread(() -> {
            byte[] b = new byte[4096];
            try (InputStream s = p.getInputStream()) {
                for (int n; (n = s.read(b)) > 0; ) post(p, new String(b, 0, n, StandardCharsets.UTF_8));
            } catch (IOException ignored) { }
        }).start();
        new Thread(() -> {
            try (BufferedReader r = new BufferedReader(
                    new InputStreamReader(p.getErrorStream(), StandardCharsets.UTF_8))) {
                for (String line; (line = r.readLine()) != null; ) {
                    if (!line.startsWith("\u0001")) { post(p, line + "\n"); continue; }
                    String[] q = line.substring(1).split("\t", -1);
                    runOnUiThread(() -> { if (p == proc) ask(q); });
                }
            } catch (IOException ignored) { }
        }).start();
    }

    private void ask(String[] q) {
        if (q.length < 3 || isFinishing()) return;
        AlertDialog.Builder b = new AlertDialog.Builder(this,
                android.R.style.Theme_Material_Light_Dialog_Alert).setCancelable(false);
        if (q[0].equals("ASK")) {
            b.setTitle(q[1].equals("W") ? "Allow writing?" : "Allow reading?").setMessage(q[2])
             .setPositiveButton("Allow", (d, w) -> send("\u0002y\n"))
             .setNegativeButton("Block", (d, w) -> send("\u0002n\n"));
        } else {
            if (q.length < 4) return;
            b.setTitle(q[2]).setMessage(q[3])
             .setPositiveButton(q[1].equals("4") ? "Yes" : "OK", (d, w) -> send("\u0002y\n"));
            if (!q[1].equals("0"))
                b.setNegativeButton(q[1].equals("4") ? "No" : "Cancel", (d, w) -> send("\u0002n\n"));
        }
        dialog = b.show();
    }

    private void send(String text) {
        if (proc == null) return;
        try {
            proc.getOutputStream().write(text.getBytes(StandardCharsets.UTF_8));
            proc.getOutputStream().flush();
        } catch (IOException ignored) { }
    }

    private void post(Process from, String text) {
        runOnUiThread(() -> { if (from == proc) log(text); });
    }

    private void log(String text) {
        out.append(text.replace("\r", ""));
        if (out.length() > 20000) out.setText(out.getText().subSequence(out.length() - 10000, out.length()));
        scroll.post(() -> scroll.fullScroll(View.FOCUS_DOWN));
    }

    private void kill() {
        if (dialog != null) dialog.dismiss();
        if (proc != null && proc.isAlive()) {
            proc.destroy();
            log("\n[killed]\n");
        }
    }

    @Override protected void onDestroy() {
        kill();
        super.onDestroy();
    }

    /* Original wallpaper: water, light and a few bubbles. */
    private static class Wallpaper extends Drawable {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        @Override public void draw(Canvas c) {
            float w = getBounds().width(), h = getBounds().height();
            p.setStyle(Paint.Style.FILL);
            p.setColor(0xFF000000);
            p.setShader(new LinearGradient(0, 0, 0, h, 0xFF4FB7F0, 0xFF07356E, Shader.TileMode.CLAMP));
            c.drawRect(0, 0, w, h, p);
            p.setShader(null);
            p.setColor(0x33FFFFFF);
            float[][] bubbles = {{.82f, .78f, .09f}, {.72f, .62f, .04f}, {.88f, .5f, .025f}, {.15f, .88f, .05f}};
            for (float[] b : bubbles) c.drawCircle(b[0] * w, b[1] * h, b[2] * w, p);
        }
        @Override public void setAlpha(int a) { }
        @Override public void setColorFilter(ColorFilter f) { }
        @Override public int getOpacity() { return PixelFormat.OPAQUE; }
    }

    /* Icon: a little program window, or a plus for Import. */
    private static class Picture extends Drawable {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final boolean add;
        Picture(boolean add) { this.add = add; }
        @Override public void draw(Canvas c) {
            float u = getBounds().width() / 48f;
            p.setColor(add ? 0xFF3DA53D : 0xFFF4F4F4);
            c.drawRoundRect(4 * u, 6 * u, 44 * u, 42 * u, 4 * u, 4 * u, p);
            p.setColor(add ? Color.WHITE : 0xFF1C5FD6);
            if (add) {
                c.drawRect(21 * u, 13 * u, 27 * u, 35 * u, p);
                c.drawRect(13 * u, 21 * u, 35 * u, 27 * u, p);
            } else {
                c.drawRect(4 * u, 8 * u, 44 * u, 16 * u, p);
                c.drawRect(10 * u, 23 * u, 30 * u, 26 * u, p);
                c.drawRect(10 * u, 31 * u, 36 * u, 34 * u, p);
            }
        }
        @Override public void setAlpha(int a) { }
        @Override public void setColorFilter(ColorFilter f) { }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }
}
