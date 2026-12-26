package com.fishgang.exeengine;

import android.app.*;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.view.View;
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
    private LinearLayout programs;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout root = column(LinearLayout.VERTICAL);
        LinearLayout bar = column(LinearLayout.HORIZONTAL);
        button(bar, "Import", v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("*/*");
            startActivityForResult(i, 1);
        });
        button(bar, "Kill", v -> kill());
        button(bar, "Clear", v -> out.setText(""));
        button(bar, "Files: allow", v -> {
            mode = (mode + 1) % 3;
            ((Button) v).setText("Files: " + modes[mode]);
        });
        root.addView(bar);

        HorizontalScrollView list = new HorizontalScrollView(this);
        programs = column(LinearLayout.HORIZONTAL);
        list.addView(programs);
        root.addView(list);

        out = new TextView(this);
        out.setTypeface(Typeface.MONOSPACE);
        out.setTextColor(0xFFFFFFFF);
        out.setText("Ready (build 2)\n");
        scroll = new ScrollView(this);
        scroll.addView(out);
        root.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));

        LinearLayout row = column(LinearLayout.HORIZONTAL);
        EditText in = new EditText(this);
        in.setSingleLine();
        row.addView(in, new LinearLayout.LayoutParams(0, -2, 1));
        button(row, "Send", v -> {
            if (proc == null || !proc.isAlive()) return;
            String text = in.getText().toString();
            log(text + "\n");
            send(text + "\r\n");
            in.setText("");
        });
        root.addView(row);
        setContentView(root);
        refresh();
    }

    private LinearLayout column(int orientation) {
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(orientation);
        return l;
    }

    private void button(LinearLayout parent, String text, View.OnClickListener click) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setOnClickListener(click);
        parent.addView(b);
    }

    private File apps() {
        File d = new File(getFilesDir(), "apps");
        d.mkdirs();
        return d;
    }

    private void refresh() {
        programs.removeAllViews();
        File[] files = apps().listFiles();
        if (files == null) return;
        Arrays.sort(files);
        for (File f : files) button(programs, f.getName(), v -> {
            Toast.makeText(this, "Tapped " + f.getName(), Toast.LENGTH_SHORT).show();
            try { run(f); }
            catch (Exception e) { log("Error: " + e + "\n"); }
        });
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
        }
        refresh();
    }

    private void run(File exe) {
        if (proc != null && proc.isAlive()) {
            log("A program is already running. Tap Kill first.\n");
            return;
        }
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
        AlertDialog.Builder b = new AlertDialog.Builder(this).setCancelable(false);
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
}
