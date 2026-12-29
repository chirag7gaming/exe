package com.fishgang.exeengine;

import android.app.*;
import android.content.*;
import android.content.pm.PackageManager;
import android.os.*;
import java.lang.Process;
import android.provider.Settings;
import android.database.Cursor;
import android.graphics.*;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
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
    private File saving;
    private FrameLayout desk;
    private final java.util.HashMap<Integer, Pad> pads = new java.util.HashMap<>();
    private final java.util.HashMap<Integer, LinearLayout> menuBars = new java.util.HashMap<>();
    private final java.util.HashMap<String, java.util.ArrayList<String[]>> menus = new java.util.HashMap<>();
    private boolean setting;                 // true while the program sets a text box
    /* windows the running program created: handle -> view on screen */
    private final java.util.HashMap<Integer, View> views = new java.util.HashMap<>();
    private final java.util.HashMap<Integer, FrameLayout> bodies = new java.util.HashMap<>();
    private final java.util.HashMap<Integer, TextView> captions = new java.util.HashMap<>();
    private final StringBuilder report = new StringBuilder();

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        LinearLayout root = box(LinearLayout.VERTICAL);
        desk = new FrameLayout(this);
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
        key(bar, "Report", 0xFF5A9BFF, 0xFF1C5FD6, v -> popup().setTitle("Last run")
                .setMessage(report.length() == 0 ? "Nothing has run yet." : report.toString())
                .setPositiveButton("Close", null).show());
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
        Drawable picture = name.equals("My Computer") ? new FishScreen() : new Picture(add);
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


    /* ---- where C: lives ---- */
    private final String[] places = {"App private (/data/data)", "Android/data", "Download", "EXE Engine"};

    private File[] roots() {
        File sd = Environment.getExternalStorageDirectory();
        return new File[]{new File(getFilesDir(), "sandbox"), new File(getExternalFilesDir(null), "sandbox"),
                new File(sd, "Download"), new File(sd, "EXE Engine")};
    }

    private int place() {
        return getPreferences(MODE_PRIVATE).getInt("place", 0);
    }

    /* The two public folders need a storage permission first. */
    private boolean allowed(int i) {
        if (i < 2) return true;
        if (Build.VERSION.SDK_INT >= 30) {
            if (Environment.isExternalStorageManager()) return true;
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName())));
            return false;
        }
        if (checkSelfPermission("android.permission.WRITE_EXTERNAL_STORAGE") == PackageManager.PERMISSION_GRANTED) return true;
        requestPermissions(new String[]{"android.permission.WRITE_EXTERNAL_STORAGE"}, 3);
        return false;
    }

    private File drive() {
        File d = roots()[place()];
        d.mkdirs();
        return d;
    }

    private AlertDialog.Builder popup() {
        return new AlertDialog.Builder(this, android.R.style.Theme_Material_Light_Dialog_Alert);
    }

    private void choosePlace() {
        popup().setTitle("Where should C: be?").setSingleChoiceItems(places, place(), (d, i) -> {
            d.dismiss();
            if (!allowed(i)) {
                log("Allow storage access, then choose the location again.\n");
                return;
            }
            Runnable use = () -> {
                getPreferences(MODE_PRIVATE).edit().putInt("place", i).apply();
                log("C: is now " + drive() + "\n");
            };
            if (i < 2) { use.run(); return; }
            popup().setTitle("Shared folder")
                .setMessage("Programs can read and overwrite files in " + roots()[i]
                        + ". Set Files to ask if you want to approve each one.")
                .setPositiveButton("Use it", (x, w) -> use.run())
                .setNegativeButton("Cancel", null).show();
        }).show();
    }

    private void explore(File dir) {
        File[] found = dir.listFiles();
        if (found == null) found = new File[0];
        Arrays.sort(found);
        File[] list = found;
        String[] names = new String[list.length];
        for (int i = 0; i < list.length; i++) names[i] = list[i].getName() + (list[i].isDirectory() ? "/" : "");
        AlertDialog.Builder b = popup()
                .setTitle("C:\\" + dir.getPath().substring(drive().getPath().length()).replace('/', '\\'))
                .setNeutralButton("Change location", (d, w) -> choosePlace())
                .setNegativeButton("Close", null);
        if (list.length == 0) b.setMessage("Empty.\n" + dir);
        else b.setItems(names, (d, i) -> {
            if (list[i].isDirectory()) explore(list[i]);
            else actions(list[i]);
        });
        b.show();
    }

    private void actions(File f) {
        popup().setTitle(f.getName()).setItems(new String[]{"Open in HTML Viewer", "Save a copy", "Delete", "Edit in Notepad"}, (d, i) -> {
            if (i == 3) notepad(f);
            else if (i == 0) view(f);
            else if (i == 1) {
                saving = f;
                Intent s = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE);
                s.setType("application/octet-stream").putExtra(Intent.EXTRA_TITLE, f.getName());
                startActivityForResult(s, 2);
            } else popup().setTitle("Delete " + f.getName() + "?")
                    .setPositiveButton("Delete", (x, w) -> log(f.delete() ? "Deleted\n" : "Could not delete\n"))
                    .setNegativeButton("Cancel", null).show();
        }).show();
    }

    private void view(File f) {
        Uri uri = new Uri.Builder().scheme("content").authority("com.fishgang.exeengine.files")
                .path(f.getAbsolutePath()).build();
        String low = f.getName().toLowerCase();
        Intent v = new Intent(Intent.ACTION_VIEW)
                .setDataAndType(uri, low.endsWith(".html") || low.endsWith(".htm") ? "text/html" : "text/plain")
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try {
            startActivity(new Intent(v).setPackage("com.android.htmlviewer"));
        } catch (ActivityNotFoundException missing) {
            try { startActivity(v); }
            catch (ActivityNotFoundException none) { log("No app can open this file.\n"); }
        }
    }

    private void copy(File from, Uri to) {
        try (InputStream in = new FileInputStream(from);
             OutputStream os = getContentResolver().openOutputStream(to)) {
            byte[] b = new byte[8192];
            for (int n; (n = in.read(b)) > 0; ) os.write(b, 0, n);
            log("Copy saved\n");
        } catch (IOException e) {
            log("Save failed: " + e.getMessage() + "\n");
        }
    }

    /* Lends one file, read-only, to the app that was asked to open it. */
    public static class Share extends ContentProvider {
        @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
            if (!"r".equals(mode)) throw new FileNotFoundException("read only");
            return ParcelFileDescriptor.open(new File(uri.getPath()), ParcelFileDescriptor.MODE_READ_ONLY);
        }
        @Override public boolean onCreate() { return true; }
        @Override public String getType(Uri uri) { return "text/plain"; }
        @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) { return null; }
        @Override public Uri insert(Uri u, ContentValues v) { return null; }
        @Override public int delete(Uri u, String s, String[] a) { return 0; }
        @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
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
        icon("My Computer", false, v -> explore(drive()));
        icon("Notepad", false, v -> notepad(new File(drive(), "untitled.txt")));
        File[] files = apps().listFiles();
        if (files == null) return;
        Arrays.sort(files);
        for (File f : files) icon(f.getName(), false, v -> run(f));
    }

    @Override protected void onActivityResult(int req, int result, Intent data) {
        if (req == 2 && result == RESULT_OK && data != null && saving != null) copy(saving, data.getData());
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
        report.setLength(0);
        closeWindows();
        note(exe.getName() + "  (Files: " + modes[mode] + ")");
        ProcessBuilder pb = new ProcessBuilder(
                getApplicationInfo().nativeLibraryDir + "/libengine.so",
                "--files=" + modes[mode], exe.getAbsolutePath());
        pb.directory(getFilesDir());
        pb.environment().put("EXE_UI", "1");
        if (!allowed(place())) { log("Storage access is needed for this C: location.\n"); return; }
        pb.environment().put("EXE_SANDBOX", drive().getAbsolutePath());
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
                    java.util.ArrayList<String> batch = new java.util.ArrayList<>();
                    batch.add(line);
                    while (batch.size() < 200 && r.ready() && (line = r.readLine()) != null) batch.add(line);
                    runOnUiThread(() -> {
                        for (String s : batch)
                            if (p == proc) event(s.startsWith("\u0001") ? s.substring(1).split("\t", -1) : null, s);
                    });
                }
                runOnUiThread(() -> { if (p == proc) closeWindows(); });
            } catch (IOException ignored) { }
        }).start();
    }

    /* one line from the engine: a question, a route, a report entry or a message */
    private void event(String[] q, String line) {
        if (q == null) {
            log(line + "\n");
            if (line.startsWith("[sandbox]") || line.startsWith("engine:")) note(line);
        } else if (q[0].equals("CALL") && q.length > 2) {
            boolean moved = q[1].equals("CreateWindowExA") || q[1].equals("MessageBoxA") || q[1].startsWith("GetOpenFile") || q[1].startsWith("GetSaveFile") || q[1].equals("WinExec") || q[1].equals("ShellExecuteA");
            note((moved ? "translated  " : "handled     ") + q[1] + " x" + q[2]);
        } else if (q[0].equals("OPEN") && q.length > 2) {
            note("opened in app  " + q[2]);
            File f = q[2].isEmpty() ? new File(drive(), "untitled.txt")
                    : new File(drive(), q[2].replaceFirst("^[Cc]:", "").replace('\\', '/'));
            if (q[1].equals("html")) view(f); else notepad(f);
        } else if (q[0].equals("WIN") && q.length > 2) {
            windowEvent(q);
        } else if (q[0].equals("DRAW") && q.length > 8) {
            Pad pad = pads.get(Integer.parseInt(q[1]));
            if (pad != null) pad.draw(q);
        } else if (q[0].equals("PICK") && q.length > 1) {
            pick(q[1].equals("save"));
        } else if (q[0].equals("URL") && q.length > 1) {
            note("link requested  " + q[1]);
            popup().setTitle("Open this link?").setMessage(q[1])
                    .setPositiveButton("Open", (d, w) -> {
                        try { startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(q[1]))); }
                        catch (ActivityNotFoundException e) { log("No app can open this link.\n"); }
                    })
                    .setNegativeButton("Block", null).show();
        } else ask(q);
    }

    private void windowEvent(String[] q) {
        int h = Integer.parseInt(q[2]);
        if (q[1].equals("new") && q.length > 10) {
            newWindow(h, Integer.parseInt(q[3]), q[4], Integer.parseInt(q[5]), Integer.parseInt(q[6]),
                    Integer.parseInt(q[7]), Integer.parseInt(q[8]), q[9].equals("1"), q[10]);
        } else if (q[1].equals("show") && views.containsKey(h)) {
            views.get(h).setVisibility(q[3].equals("1") ? View.VISIBLE : View.GONE);
        } else if (q[1].equals("text") && captions.containsKey(h)) {
            captions.get(h).setText(q[3]);
        } else if (q[1].equals("hex") && captions.containsKey(h)) {
            String hex = q.length > 3 ? q[3] : "";
            byte[] b = new byte[hex.length() / 2];
            for (int i = 0; i < b.length; i++) b[i] = (byte) Integer.parseInt(hex.substring(2 * i, 2 * i + 2), 16);
            setting = true;
            captions.get(h).setText(new String(b, StandardCharsets.UTF_8));
            setting = false;
        } else if (q[1].equals("check") && captions.get(h) instanceof CompoundButton) {
            captions.get(h).setTag(q[3].equals("1"));
            ((CompoundButton) captions.get(h)).setChecked(q[3].equals("1"));
        } else if (q[1].equals("menu") && menuBars.containsKey(h) && q.length > 5) {
            addMenuItem(h, q[3], q[4], q[5]);
        } else if (q[1].equals("del") && views.containsKey(h)) {
            menuBars.remove(h);
            pads.remove(h);
            View v = views.remove(h);
            if (v.getParent() != null) ((ViewGroup) v.getParent()).removeView(v);
            bodies.remove(h);
            captions.remove(h);
        }
    }

    /* Windows pixels are treated as dp. */
    private void newWindow(int h, int parent, String kind, int x, int y, int w, int ht, boolean shown, String text) {
        View v;
        if (kind.equals("w")) {
            LinearLayout frame = box(LinearLayout.VERTICAL);
            frame.setBackground(fill(0xFFECE9D8, 0xFFECE9D8, 0xFF0A55DD, 8));
            frame.setPadding(dp(3), dp(3), dp(3), dp(3));
            frame.setClickable(true);
            LinearLayout head = box(LinearLayout.HORIZONTAL);
            head.setBackground(fill(0xFF2F8CFF, 0xFF0046C8, 0, 6));
            head.setGravity(Gravity.CENTER_VERTICAL);
            TextView caption = new TextView(this);
            caption.setText(text);
            caption.setTextColor(Color.WHITE);
            caption.setSingleLine();
            caption.setPadding(dp(8), dp(4), 0, dp(4));
            head.addView(caption, new LinearLayout.LayoutParams(0, -2, 1));
            key(head, "Keys", 0xFF5A9BFF, 0xFF1C5FD6, c -> {
                Pad target = pads.get(h);
                if (target == null) return;
                target.requestFocus();
                ((android.view.inputmethod.InputMethodManager) getSystemService(INPUT_METHOD_SERVICE))
                        .showSoftInput(target, 0);
            });
            key(head, "X", 0xFFF08060, 0xFFC0341D, c -> send("\u0002x " + h + "\n"));
            frame.addView(head);
            LinearLayout menuBar = box(LinearLayout.HORIZONTAL);
            frame.addView(menuBar);
            menuBars.put(h, menuBar);
            FrameLayout body = new FrameLayout(this);
            frame.addView(body, new LinearLayout.LayoutParams(dp(w), dp(Math.max(40, ht - 30))));
            Pad pad = new Pad(this, h, dp(w), dp(Math.max(40, ht - 30)));
            body.addView(pad);
            pads.put(h, pad);
            pad.requestFocus();
            FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(-2, -2);
            p.leftMargin = dp(x);
            p.topMargin = dp(y);
            desk.addView(frame, p);
            drag(caption, frame);
            bodies.put(h, body);
            captions.put(h, caption);
            window.setVisibility(View.GONE);        // the console steps aside
            v = frame;
        } else {
            FrameLayout body = bodies.get(parent);
            if (body == null) return;
            TextView t = kind.equals("e") ? new EditText(this) : kind.equals("k") ? new CheckBox(this)
                    : kind.equals("r") ? new RadioButton(this) : new TextView(this);
            t.setText(text);
            t.setTextColor(Color.BLACK);
            if (kind.equals("e")) {
                t.setBackground(fill(Color.WHITE, Color.WHITE, 0xFF7F9DB9, 0));
                t.setPadding(dp(4), dp(2), dp(4), dp(2));
                t.setGravity(Gravity.TOP);
                t.setTextSize(14);
                t.addTextChangedListener(new android.text.TextWatcher() {
                    public void beforeTextChanged(CharSequence s, int a, int b, int c) { }
                    public void onTextChanged(CharSequence s, int a, int b, int c) { }
                    public void afterTextChanged(android.text.Editable s) {
                        if (setting) return;
                        byte[] bytes = s.toString().getBytes(StandardCharsets.UTF_8);
                        StringBuilder hex = new StringBuilder();
                        for (int i = 0; i < Math.min(bytes.length, 8000); i++) hex.append(String.format("%02x", bytes[i] & 255));
                        send("\u0002t " + h + " " + hex + "\n");
                    }
                });
            }
            if (t instanceof CompoundButton) {
                CompoundButton box = (CompoundButton) t;
                box.setButtonTintList(android.content.res.ColorStateList.valueOf(0xFF1C5FD6));
                box.setTextSize(13);
                box.setOnClickListener(c -> {
                    box.setChecked(Boolean.TRUE.equals(box.getTag()));   // the program decides the state
                    send("\u0002c " + h + "\n");
                });
            }
            if (kind.equals("b")) {
                t.setGravity(Gravity.CENTER);
                t.setBackground(fill(Color.WHITE, 0xFFD6D2C2, 0xFF33558A, 4));
                t.setOnClickListener(c -> send("\u0002c " + h + "\n"));
            }
            FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(dp(w), dp(ht));
            p.leftMargin = dp(x);
            p.topMargin = dp(y);
            body.addView(t, p);
            captions.put(h, t);
            v = t;
        }
        v.setVisibility(shown ? View.VISIBLE : View.GONE);
        views.put(h, v);
    }

    private void drag(View handle, View frame) {
        float[] from = new float[2];
        handle.setOnTouchListener((v, e) -> {
            FrameLayout.LayoutParams p = (FrameLayout.LayoutParams) frame.getLayoutParams();
            if (e.getAction() == MotionEvent.ACTION_MOVE) {
                p.leftMargin += (int) (e.getRawX() - from[0]);
                p.topMargin += (int) (e.getRawY() - from[1]);
                frame.setLayoutParams(p);
            }
            from[0] = e.getRawX();
            from[1] = e.getRawY();
            return true;
        });
    }

    private void closeWindows() {
        for (View v : views.values())
            if (v.getParent() != null) ((ViewGroup) v.getParent()).removeView(v);
        views.clear();
        bodies.clear();
        captions.clear();
        pads.clear();
        menuBars.clear();
        menus.clear();
    }

    private void addMenuItem(int h, String title, String id, String text) {
        String key = h + "/" + title;
        if (!menus.containsKey(key)) {
            java.util.ArrayList<String[]> list = new java.util.ArrayList<>();
            menus.put(key, list);
            TextView top = key(menuBars.get(h), title, 0xFFECE9D8, 0xFFDDD9C8, v -> {
                PopupMenu popup = new PopupMenu(this, v);
                for (int i = 0; i < list.size(); i++) popup.getMenu().add(0, i, i, list.get(i)[1]);
                popup.setOnMenuItemClickListener(item -> {
                    send("\u0002n " + h + " " + list.get(item.getItemId())[0] + "\n");
                    return true;
                });
                popup.show();
            });
            top.setTextColor(Color.BLACK);
        }
        for (String[] old : menus.get(key)) if (old[0].equals(id)) return;
        menus.get(key).add(new String[]{id, text});
    }

    /* The program's Open or Save dialog, limited to the files in C: */
    private void pick(boolean save) {
        AlertDialog.Builder b = popup().setCancelable(false).setTitle(save ? "Save as" : "Open")
                .setNegativeButton("Cancel", (d, w) -> send("\u0002f \n"));
        if (save) {
            EditText name = new EditText(this);
            name.setSingleLine();
            name.setHint("file name");
            b.setView(name).setPositiveButton("Save", (d, w) -> send("\u0002f " + name.getText().toString().trim() + "\n"));
        } else {
            File[] all = drive().listFiles(File::isFile);
            File[] files = all == null ? new File[0] : all;
            String[] names = new String[files.length];
            for (int i = 0; i < files.length; i++) names[i] = files[i].getName();
            if (names.length == 0) b.setMessage("No files in C: yet.");
            else b.setItems(names, (d, i) -> send("\u0002f " + names[i] + "\n"));
        }
        dialog = b.show();
    }

    private void note(String line) {
        if (report.length() < 8000) report.append(line).append('\n');
    }

    private void notepad(File f) {
        EditText text = new EditText(this);
        text.setTypeface(Typeface.MONOSPACE);
        text.setGravity(Gravity.TOP);
        text.setMinLines(10);
        if (f.length() > 200000) { log("Too big for Notepad.\n"); return; }
        if (f.isFile()) {
            try (InputStream in = new FileInputStream(f)) {
                byte[] b = new byte[(int) f.length()];
                new DataInputStream(in).readFully(b);
                text.setText(new String(b, StandardCharsets.UTF_8));
            } catch (IOException e) { log("Could not read: " + e.getMessage() + "\n"); return; }
        }
        popup().setTitle(f.getName() + " - Notepad").setView(text)
                .setPositiveButton("Save", (d, w) -> {
                    try (OutputStream o = new FileOutputStream(f)) {
                        o.write(text.getText().toString().getBytes(StandardCharsets.UTF_8));
                        log("Saved " + f.getName() + "\n");
                    } catch (IOException e) { log("Could not save: " + e.getMessage() + "\n"); }
                })
                .setNegativeButton("Close", null).show();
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
             .setPositiveButton(q[1].equals("4") || q[1].equals("3") ? "Yes" : "OK", (d, w) -> send("\u0002y\n"));
            if (!q[1].equals("0"))
                b.setNegativeButton(q[1].equals("4") || q[1].equals("3") ? "No" : "Cancel", (d, w) -> send("\u0002n\n"));
            if (q[1].equals("3")) b.setNeutralButton("Cancel", (d, w) -> send("\u0002c\n"));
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
        closeWindows();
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

    /* The drawing surface of one window. Coordinates arrive as Windows pixels = dp. */
    private class Pad extends View {
        private final Bitmap bitmap;
        private final Canvas canvas;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final int handle;

        /* Android key -> Windows virtual key and character */
        private boolean press(KeyEvent e) {
            int code = e.getKeyCode(), vk = 0, ch = e.getUnicodeChar();
            if (code >= KeyEvent.KEYCODE_A && code <= KeyEvent.KEYCODE_Z) vk = 65 + code - KeyEvent.KEYCODE_A;
            else if (code >= KeyEvent.KEYCODE_0 && code <= KeyEvent.KEYCODE_9) vk = 48 + code - KeyEvent.KEYCODE_0;
            else if (code == KeyEvent.KEYCODE_DPAD_LEFT) vk = 37;
            else if (code == KeyEvent.KEYCODE_DPAD_UP) vk = 38;
            else if (code == KeyEvent.KEYCODE_DPAD_RIGHT) vk = 39;
            else if (code == KeyEvent.KEYCODE_DPAD_DOWN) vk = 40;
            else if (code == KeyEvent.KEYCODE_ENTER) { vk = 13; ch = 13; }
            else if (code == KeyEvent.KEYCODE_DEL) { vk = 8; ch = 8; }
            else if (code == KeyEvent.KEYCODE_ESCAPE) { vk = 27; ch = 27; }
            else if (code == KeyEvent.KEYCODE_TAB) { vk = 9; ch = 9; }
            else if (code == KeyEvent.KEYCODE_SPACE) vk = 32;
            if (vk == 0 && (ch == 0 || code == KeyEvent.KEYCODE_BACK)) return false;
            send("\u0002k " + handle + " " + vk + " " + (ch > 0 && ch < 256 ? ch : 0) + "\n");
            return true;
        }

        @Override public boolean onKeyDown(int code, KeyEvent e) {
            return press(e) || super.onKeyDown(code, e);
        }

        @Override public boolean onCheckIsTextEditor() { return true; }

        @Override public android.view.inputmethod.InputConnection onCreateInputConnection(
                android.view.inputmethod.EditorInfo info) {
            info.inputType = android.text.InputType.TYPE_NULL;
            return new android.view.inputmethod.BaseInputConnection(this, false) {
                @Override public boolean commitText(CharSequence text, int cursor) {
                    for (int i = 0; i < text.length(); i++)
                        if (text.charAt(i) < 256) send("\u0002k " + handle + " 0 " + (int) text.charAt(i) + "\n");
                    return true;
                }
            };
        }

        Pad(Context context, int handle, int width, int height) {
            super(context);
            setFocusable(true);
            setFocusableInTouchMode(true);
            this.handle = handle;
            bitmap = Bitmap.createBitmap(Math.max(1, width), Math.max(1, height), Bitmap.Config.ARGB_8888);
            canvas = new Canvas(bitmap);
            float d = getResources().getDisplayMetrics().density;
            canvas.scale(d, d);
        }

        private int rgb(String bgr) {                  // Windows colours are BGR
            int c = Integer.parseInt(bgr);
            return Color.rgb(c & 255, c >> 8 & 255, c >> 16 & 255);
        }

        void draw(String[] q) {
            float a = Float.parseFloat(q[3]), b = Float.parseFloat(q[4]);
            float c = Float.parseFloat(q[5]), d = Float.parseFloat(q[6]);
            boolean fill = !q[7].equals("-1"), line = !q[8].equals("-1");
            paint.setStrokeWidth(1.5f);
            if (q[2].equals("clear")) canvas.drawColor(rgb(q[7]));
            else if (q[2].equals("text") && q.length > 9) {
                paint.setStyle(Paint.Style.FILL);
                paint.setTextSize(14);
                if (fill) {
                    paint.setColor(rgb(q[7]));
                    canvas.drawRect(a, b, a + paint.measureText(q[9]), b + 17, paint);
                }
                paint.setColor(rgb(q[8]));
                canvas.drawText(q[9], a, b + 13, paint);
            } else if (q[2].equals("line")) {
                if (line) { paint.setColor(rgb(q[8])); canvas.drawLine(a, b, c, d, paint); }
            } else {
                RectF r = new RectF(a, b, c, d);
                boolean oval = q[2].equals("oval");
                if (fill) {
                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(rgb(q[7]));
                    if (oval) canvas.drawOval(r, paint); else canvas.drawRect(r, paint);
                }
                if (line) {
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setColor(rgb(q[8]));
                    if (oval) canvas.drawOval(r, paint); else canvas.drawRect(r, paint);
                }
            }
            invalidate();
        }

        @Override protected void onDraw(Canvas c) {
            c.drawBitmap(bitmap, 0, 0, null);
        }

        @Override public boolean onTouchEvent(MotionEvent e) {
            int msg = e.getAction() == MotionEvent.ACTION_DOWN ? 0x201
                    : e.getAction() == MotionEvent.ACTION_MOVE ? 0x200
                    : e.getAction() == MotionEvent.ACTION_UP ? 0x202 : 0;
            if (msg == 0x201) requestFocus();
            if (msg != 0) {
                float d = getResources().getDisplayMetrics().density;
                send("\u0002m " + handle + " " + msg + " " + (int) (e.getX() / d) + " " + (int) (e.getY() / d) + "\n");
            }
            return true;
        }
    }

    /* My Computer: an old beige monitor with a fish swimming on it. */
    private static class FishScreen extends Drawable {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private void box(Canvas c, int color, float l, float t, float r, float b, float round) {
            float u = getBounds().width() / 48f;
            p.setColor(color);
            c.drawRoundRect(l * u, t * u, r * u, b * u, round * u, round * u, p);
        }
        @Override public void draw(Canvas c) {
            float u = getBounds().width() / 48f;
            box(c, 0xFFD8CFAE, 4, 4, 44, 36, 5);       // case
            box(c, 0xFF0F6F74, 9, 8, 39, 30, 3);       // screen
            box(c, 0xFFB9AF8C, 18, 36, 30, 40, 0);     // neck
            box(c, 0xFFD8CFAE, 8, 39, 40, 45, 3);      // base
            box(c, 0xFF6A6450, 26, 41.5f, 36, 42.8f, 0); // disk slot
            box(c, 0xFFFFA630, 16, 14, 31, 24, 8);     // fish body
            android.graphics.Path tail = new android.graphics.Path();
            tail.moveTo(30 * u, 19 * u);
            tail.lineTo(36 * u, 13.5f * u);
            tail.lineTo(36 * u, 24.5f * u);
            tail.close();
            c.drawPath(tail, p);
            box(c, 0xFF10252A, 19, 16.5f, 21.4f, 18.9f, 2); // eye
        }
        @Override public void setAlpha(int a) { }
        @Override public void setColorFilter(ColorFilter f) { }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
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
