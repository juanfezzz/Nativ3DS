package local.homemenu.phone;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.util.SparseIntArray;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

/** The lower screen as large as it fits, 4:3, HOME beside it, always, and the console's buttons if they are on. */
final class ScreenView extends SurfaceView implements SurfaceHolder.Callback {
    interface Listener {
        void touch(boolean down, float x, float y);
        void home();
        void pad(int buttons, float x, float y); // each change
        void menu(); // the text with the delay: the connection's options
    }

    private final Listener listener;
    private final Paint smooth = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF screen = new RectF(), home = new RectF(), info = new RectF(), toggle = new RectF();
    private final Pad pad = new Pad();
    private final SharedPreferences settings;
    private Bitmap picture;
    private String status = "";
    private boolean ready, homeDown;
    private int finger = -1; // the one on the screen
    private boolean controls; // the buttons are shown
    private int stick = -1, held; // the finger on the circle pad; the buttons down
    private float stickX, stickY;
    private final SparseIntArray thumbs = new SparseIntArray(); // the other fingers: what each one presses

    ScreenView(Context context, Listener listener) {
        super(context);
        this.listener = listener;
        settings = context.getSharedPreferences("screen", Context.MODE_PRIVATE);
        controls = settings.getBoolean("controls", true);
        getHolder().addCallback(this);
        setKeepScreenOn(true);
    }

    // drawn where it is decoded: no wait for the interface's thread
    void show(Bitmap next) {
        synchronized (this) {
            picture = next;
            draw();
        }
    }

    void status(String text) {
        synchronized (this) {
            if (text.equals(status)) return;
            status = text;
            draw();
        }
    }

    private void draw() {
        if (!ready) return;
        Canvas c = getHolder().lockHardwareCanvas();
        if (c == null) return;
        try {
            c.drawColor(Color.BLACK);
            if (picture != null) c.drawBitmap(picture, null, screen, smooth);
            if (controls) pad.draw(c, paint, held, stickX, stickY);
            float r = home.width() / 2;
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(homeDown ? 0xFF3A4A58 : 0xFF1B242C);
            c.drawRoundRect(home, r * 0.45f, r * 0.45f, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(r * 0.07f);
            paint.setColor(0xFF52636F);
            c.drawRoundRect(home, r * 0.45f, r * 0.45f, paint);
            paint.setStyle(Paint.Style.FILL);
            paint.setTextAlign(Paint.Align.CENTER);
            paint.setTypeface(Typeface.DEFAULT_BOLD);
            paint.setTextSize(r * 0.5f);
            paint.setColor(0xFFDDE6EC);
            c.drawText("HOME", home.centerX(), home.centerY() + r * 0.18f, paint);
            float round = toggle.height() * 0.35f;
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(0xFF1B242C);
            c.drawRoundRect(toggle, round, round, paint);
            paint.setTypeface(Typeface.DEFAULT);
            paint.setTextSize(toggle.height() * 0.40f);
            paint.setColor(0xFF9FB0BC);
            c.drawText(controls ? "Ocultar" : "Botones", toggle.centerX(), toggle.centerY() + toggle.height() * 0.14f, paint);
            if (!status.isEmpty()) {
                paint.setTypeface(Typeface.DEFAULT);
                paint.setTextSize(r * 0.36f);
                paint.setColor(0xFF6F808C);
                float y = info.top + r * 0.4f;
                for (String line : (controls ? status.replace("\n", " ") : status).split("\n")) {
                    c.drawText(line, info.centerX(), y, paint);
                    y += r * 0.46f;
                }
            }
        } finally {
            getHolder().unlockCanvasAndPost(c);
        }
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        synchronized (this) {
            this.width = width;
            this.height = height;
            place();
            ready = true;
            draw();
        }
    }

    private int width, height;

    private void place() {
        float density = getResources().getDisplayMetrics().density;
        float button = 56 * density, side = 76 * density; // room for HOME on one side at least
        float columns = controls ? 2 * Math.min(150 * density, width * 0.2f) : side; // the buttons: both sides
        float h = Math.min(height, (width - columns) * 3 / 4f), w = h * 4 / 3;
        float free = width - w;
        // centred if both sides have room, otherwise to the left of the button
        float left = controls || free / 2 >= side ? free / 2 : 0;
        screen.set(left, (height - h) / 2, left + w, (height + h) / 2);
        float x = (screen.right + width) / 2;
        home.set(x - button / 2, height * 0.80f - button / 2, x + button / 2, height * 0.80f + button / 2);
        float line = 34 * density, gap = 6 * density;
            if (controls) { // under the left column: the connection's delay, and the switch at its side
                pad.place(screen.left, screen.right, width, height - line - gap, density);
                float y = Math.min(height - button / 2 - gap, Math.max(height * 0.80f, pad.end() + 2 * gap + button / 2));
                home.set(x - button / 2, y - button / 2, x + button / 2, y + button / 2);
                float middle = screen.left / 2;
                info.set(0, height - line, middle, height);
                toggle.set(middle + gap, height - line, screen.left - gap, height - gap / 2);
            } else {
                info.set(screen.right, height * 0.05f, width, height * 0.05f + button);
                float half = Math.min(42 * density, (width - screen.right) / 2 - gap / 2);
                toggle.set(x - half, height * 0.55f - line / 2, x + half, height * 0.55f + line / 2);
            }
    }

    @Override public void surfaceCreated(SurfaceHolder holder) { }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        synchronized (this) {
            ready = false;
        }
        release();
    }

    void release() {
        if (finger >= 0) listener.touch(false, 0, 0);
        finger = -1;
        homeDown = false;
        stick = -1;
        thumbs.clear();
        pressed(0, 0);
    }

    /** What the fingers beside the screen hold now, to the PC if it changed. */
    private void pressed(float x, float y) {
        int now = 0;
        for (int i = 0; i < thumbs.size(); i++) now |= thumbs.valueAt(i);
        if (now == held && x == stickX && y == stickY) return;
        if ((now & ~held) != 0) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
        synchronized (this) {
            held = now;
            stickX = x;
            stickY = y;
            draw();
        }
        listener.pad(now, x, y);
    }

    private void show(boolean buttons) {
        release();
        settings.edit().putBoolean("controls", buttons).apply();
        synchronized (this) {
            controls = buttons;
            place();
            draw();
        }
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        int i = e.getActionIndex();
        float x = e.getX(i), y = e.getY(i);
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                requestUnbufferedDispatch(e); // every movement at once, not once per frame
                // falls through
            case MotionEvent.ACTION_POINTER_DOWN:
                if (screen.contains(x, y)) {
                    if (finger < 0) {
                        finger = e.getPointerId(i);
                        send(x, y);
                    }
                } else if (grown(home).contains(x, y)) {
                    synchronized (this) {
                        homeDown = true;
                        draw();
                    }
                    performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                    listener.home();
                } else if (toggle.contains(x, y)) show(!controls);
                else if (info.contains(x, y)) listener.menu();
                else if (controls && stick < 0 && pad.onStick(x, y)) {
                    stick = e.getPointerId(i);
                    pressed(pad.axisX(x, y), pad.axisY(x, y));
                } else if (controls) {
                    thumbs.put(e.getPointerId(i), pad.at(x, y));
                    pressed(stickX, stickY);
                }
                break;
            case MotionEvent.ACTION_MOVE:
                int at = finger < 0 ? -1 : e.findPointerIndex(finger);
                if (at >= 0) send(e.getX(at), e.getY(at));
                if (!controls) break;
                float sx = stickX, sy = stickY;
                for (int k = 0; k < e.getPointerCount(); k++) { // a thumb slides from a button to the next
                    int id = e.getPointerId(k);
                    if (id == stick) {
                        sx = pad.axisX(e.getX(k), e.getY(k));
                        sy = pad.axisY(e.getX(k), e.getY(k));
                    } else if (thumbs.indexOfKey(id) >= 0) thumbs.put(id, pad.at(e.getX(k), e.getY(k)));
                }
                pressed(sx, sy);
                break;
            case MotionEvent.ACTION_POINTER_UP:
                int gone = e.getPointerId(i);
                if (gone == finger) {
                    finger = -1;
                    listener.touch(false, 0, 0);
                } else if (gone == stick) {
                    stick = -1;
                    pressed(0, 0);
                } else if (thumbs.indexOfKey(gone) >= 0) {
                    thumbs.delete(gone);
                    pressed(stickX, stickY);
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                release();
                synchronized (this) {
                    draw();
                }
                break;
            default:
                break;
        }
        return true;
    }

    private RectF grown(RectF r) {
        RectF g = new RectF(r);
        g.inset(-r.width() * 0.2f, -r.height() * 0.2f);
        return g;
    }

    private void send(float x, float y) { // a finger that slides out stays at the edge
        listener.touch(true, Math.min(1, Math.max(0, (x - screen.left) / screen.width())),
                Math.min(1, Math.max(0, (y - screen.top) / screen.height())));
    }
}
