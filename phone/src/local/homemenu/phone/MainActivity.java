package local.homemenu.phone;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Bundle;
import android.text.InputType;
import android.view.Display;
import android.view.Gravity;
import android.view.Surface;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.GridLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

/** The console's touchscreen: full screen, always on. The connection is Link's. */
public final class MainActivity extends Activity implements Link.Listener, ScreenView.Listener, SensorEventListener {
    private Link link;
    private ScreenView screen;
    private LinearLayout card; // over the screen while there is no connection
    private TextView title, text, digits;
    private GridLayout keys;
    private Button address;
    private String typed = "";
    private WifiManager.WifiLock wifi;
    private final float[] motion = new float[6];

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        screen = new ScreenView(this, this);
        FrameLayout all = new FrameLayout(this);
        all.setBackgroundColor(Color.BLACK);
        all.addView(screen);
        all.addView(card(), new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        setContentView(all);
        fastest();
        String name = Build.MODEL.toLowerCase().startsWith(Build.MANUFACTURER.toLowerCase()) ? Build.MODEL : Build.MANUFACTURER + " " + Build.MODEL;
        link = new Link(this, name, this);
        WifiManager manager = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
        wifi = manager.createWifiLock(Build.VERSION.SDK_INT >= 29 ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY : WifiManager.WIFI_MODE_FULL_HIGH_PERF, "screen");
        wifi.setReferenceCounted(false);
    }

    @Override
    protected void onStart() {
        super.onStart();
        wifi.acquire();
        link.start();
        SensorManager sensors = (SensorManager) getSystemService(SENSOR_SERVICE);
        for (int type : new int[]{Sensor.TYPE_ACCELEROMETER, Sensor.TYPE_GYROSCOPE}) {
            Sensor s = sensors.getDefaultSensor(type);
            if (s != null) sensors.registerListener(this, s, SensorManager.SENSOR_DELAY_GAME);
        }
    }

    @Override
    protected void onStop() {
        super.onStop();
        ((SensorManager) getSystemService(SENSOR_SERVICE)).unregisterListener(this);
        screen.release();
        link.stop();
        wifi.release();
    }

    @Override
    protected void onRestart() { // a stopped Link doesn't start again: its threads may still be ending
        super.onRestart();
        String name = Build.MODEL;
        link = new Link(this, name, this);
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) return;
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController bars = getWindow().getInsetsController();
            if (bars != null) {
                bars.hide(WindowInsets.Type.systemBars());
                bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
        }
    }

    /** The display's fastest mode at its resolution: a picture waits less for its turn. */
    private void fastest() {
        Display display = getWindowManager().getDefaultDisplay();
        Display.Mode best = display.getMode();
        for (Display.Mode m : display.getSupportedModes())
            if (m.getPhysicalWidth() == best.getPhysicalWidth() && m.getPhysicalHeight() == best.getPhysicalHeight()
                    && m.getRefreshRate() > best.getRefreshRate()) best = m;
        WindowManager.LayoutParams p = getWindow().getAttributes();
        p.preferredDisplayModeId = best.getModeId();
        getWindow().setAttributes(p);
    }

    // ---- the card ----

    private int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    private TextView line(float size, int colour) {
        TextView t = new TextView(this);
        t.setTextSize(size);
        t.setTextColor(colour);
        t.setGravity(Gravity.CENTER);
        return t;
    }

    private View card() {
        card = new LinearLayout(this);
        card.setGravity(Gravity.CENTER);
        card.setBackgroundColor(0xE60C1218);
        LinearLayout words = new LinearLayout(this);
        words.setOrientation(LinearLayout.VERTICAL);
        words.setGravity(Gravity.CENTER);
        words.setPadding(dp(24), dp(12), dp(24), dp(12));
        title = line(24, Color.WHITE);
        text = line(15, 0xFF9FB0BC);
        text.setPadding(0, dp(10), 0, dp(10));
        text.setMaxWidth(dp(420));
        digits = line(38, 0xFFFFD75E);
        digits.setLetterSpacing(0.25f);
        address = new Button(this, null, android.R.attr.borderlessButtonStyle);
        address.setText("Escribir la dirección del PC");
        address.setAllCaps(false);
        address.setTextColor(0xFF5CC8F5);
        address.setOnClickListener(v -> menu());
        words.addView(title);
        words.addView(text);
        words.addView(digits);
        words.addView(address);
        card.addView(words);
        keys = new GridLayout(this);
        keys.setColumnCount(3);
        for (String key : new String[]{"1", "2", "3", "4", "5", "6", "7", "8", "9", "", "0", "⌫"}) {
            TextView k = line(24, Color.WHITE);
            k.setText(key);
            GridLayout.LayoutParams p = new GridLayout.LayoutParams();
            p.width = dp(76);
            p.height = dp(58);
            p.setMargins(dp(4), dp(4), dp(4), dp(4));
            if (!key.isEmpty()) {
                android.graphics.drawable.GradientDrawable back = new android.graphics.drawable.GradientDrawable();
                back.setColor(0xFF24313C);
                back.setCornerRadius(dp(12));
                k.setBackground(back);
                k.setOnClickListener(v -> key(key));
            }
            keys.addView(k, p);
        }
        card.addView(keys);
        searching();
        return card;
    }

    private void searching() {
        title.setText("Buscando el PC…");
        text.setText("Abre el menú en el PC y pulsa F2.\nCon el cable USB conectado se usa el cable; si no, la misma red WiFi.");
        digits.setVisibility(View.GONE);
        keys.setVisibility(View.GONE);
        address.setVisibility(View.VISIBLE);
        card.setVisibility(View.VISIBLE);
        typed = "";
    }

    private void key(String key) {
        if (key.equals("⌫")) typed = typed.isEmpty() ? "" : typed.substring(0, typed.length() - 1);
        else if (typed.length() < 6) typed += key;
        showDigits();
        if (typed.length() == 6 && !key.equals("⌫")) link.code(typed);
    }

    private void showDigits() {
        StringBuilder b = new StringBuilder(typed);
        while (b.length() < 6) b.append('·');
        digits.setText(b);
    }

    @Override
    public void menu() {
        EditText field = new EditText(this);
        field.setInputType(InputType.TYPE_CLASS_PHONE);
        field.setImeOptions(EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_ACTION_DONE);
        field.setHint("192.168.1.20");
        field.setText(link.address());
        new AlertDialog.Builder(this).setTitle("Dirección del PC")
                .setMessage("Solo hace falta si no lo encuentra solo. Es la que sale en el PC al pulsar F2. Vacía: buscarlo.")
                .setView(field)
                .setPositiveButton("Aceptar", (d, w) -> link.address(field.getText().toString()))
                .setNegativeButton("Cancelar", null).show();
    }

    // ---- Link.Listener ----

    @Override public void picture(Bitmap picture) { screen.show(picture); }

    @Override
    public void delay(int milliseconds, boolean usb) { screen.status((usb ? "USB" : "WiFi") + "\n" + milliseconds + " ms"); }

    @Override
    public void state(Link.State state, String detail) {
        runOnUiThread(() -> {
            switch (state) {
                case SEARCHING:
                    searching();
                    break;
                case CODE:
                    title.setText("Código");
                    text.setText("Escribe el código que se ve en la pantalla de " + detail);
                    typed = "";
                    showDigits();
                    digits.setVisibility(View.VISIBLE);
                    keys.setVisibility(View.VISIBLE);
                    address.setVisibility(View.GONE);
                    card.setVisibility(View.VISIBLE);
                    break;
                case WRONG_CODE:
                    text.setText("Ese no es. Mira el código en la pantalla de " + detail);
                    typed = "";
                    showDigits();
                    break;
                case CONNECTED:
                    card.setVisibility(View.GONE);
                    break;
            }
        });
    }

    // ---- ScreenView.Listener ----

    @Override public void touch(boolean down, float x, float y) { link.touch(down, x, y); }
    @Override public void home() { link.home(); }
    @Override public void pad(int buttons, float x, float y) { link.pad(buttons, x, y); }

    // ---- the motion sensors, on the axes of the screen as it is held ----

    @Override
    public void onSensorChanged(SensorEvent e) {
        boolean turn = e.sensor.getType() == Sensor.TYPE_GYROSCOPE;
        int at = turn ? 3 : 0;
        float x = e.values[0], y = e.values[1];
        switch (getWindowManager().getDefaultDisplay().getRotation()) {
            case Surface.ROTATION_90: motion[at] = -y; motion[at + 1] = x; break;
            case Surface.ROTATION_180: motion[at] = -x; motion[at + 1] = -y; break;
            case Surface.ROTATION_270: motion[at] = y; motion[at + 1] = -x; break;
            default: motion[at] = x; motion[at + 1] = y; break;
        }
        motion[at + 2] = e.values[2];
        if (turn) link.motion(motion);
    }

    @Override public void onAccuracyChanged(Sensor sensor, int accuracy) { }
}
