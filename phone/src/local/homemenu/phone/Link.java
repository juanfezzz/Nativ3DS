package local.homemenu.phone;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.os.Process;
import android.os.SystemClock;

import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.InterfaceAddress;
import java.net.NetworkInterface;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.concurrent.LinkedBlockingDeque;

import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

/**
 * The connection with the PC (home_menu/phone_screen.h describes the messages): the USB cable first
 * (adb reverse: the PC's port is this phone's own), then the PCs of the network. While it runs over WiFi
 * it keeps trying the cable, and moves to it when it is there.
 */
final class Link {
    interface Listener { // from the connection's threads
        void picture(Bitmap picture);
        void state(State state, String detail);
        void delay(int milliseconds, boolean usb);
    }

    enum State { SEARCHING, CODE, WRONG_CODE, CONNECTED }

    static final int PORT = 24873;

    private final Listener listener;
    private final SharedPreferences saved;
    private final byte[] id;
    private final String name;
    private volatile boolean running;
    private volatile Connection connection;
    private volatile boolean switching; // to the cable: the PC lets the old connection go at once
    private volatile String typedAddress = "";
    private Thread searching, cable;

    Link(Context context, String name, Listener listener) {
        this.listener = listener;
        this.name = name;
        saved = context.getSharedPreferences("link", Context.MODE_PRIVATE);
        String known = saved.getString("id", "");
        if (known.length() == 32) id = unhex(known);
        else {
            id = new byte[16];
            new SecureRandom().nextBytes(id);
            saved.edit().putString("id", hex(id)).apply();
        }
        typedAddress = saved.getString("address", "");
    }

    void start() {
        if (running) return;
        running = true;
        searching = new Thread(this::search, "search");
        cable = new Thread(this::watchCable, "cable");
        searching.start();
        cable.start();
    }

    void stop() {
        running = false;
        Connection c = connection;
        if (c != null) c.close();
        if (searching != null) searching.interrupt();
        if (cable != null) cable.interrupt();
    }

    void code(String code) {
        Connection c = connection;
        if (c != null) c.send('C', code.getBytes(StandardCharsets.US_ASCII));
    }

    void touch(boolean down, float x, float y) {
        Connection c = connection;
        if (c == null || !c.in) return;
        ByteBuffer b = message(5);
        b.put((byte) (down ? 1 : 0)).putShort((short) (int) (x * 65535)).putShort((short) (int) (y * 65535));
        c.send('T', b.array());
    }

    void motion(float[] accelerationAndTurn) {
        Connection c = connection;
        if (c == null || !c.in || c.queue.size() > 8) return;
        ByteBuffer b = message(24);
        for (float v : accelerationAndTurn) b.putFloat(v);
        c.send('M', b.array());
    }

    /** The buttons drawn on the screen (Pad's bits) and the circle pad, -1..1, up positive. */
    void pad(int buttons, float x, float y) {
        Connection c = connection;
        if (c == null || !c.in) return;
        ByteBuffer b = message(8);
        b.putInt(buttons).putShort((short) (int) (x * 32767)).putShort((short) (int) (y * 32767));
        c.send('G', b.array());
    }

    void home() {
        Connection c = connection;
        if (c != null && c.in) c.send('B', new byte[]{1});
    }

    String address() { return typedAddress; }

    /** For networks that don't pass broadcasts: the address the PC's window shows. */
    void address(String text) {
        typedAddress = text.trim();
        saved.edit().putString("address", typedAddress).apply();
        Connection c = connection;
        if (c != null && !c.in) c.close();
        if (searching != null) searching.interrupt();
    }

    // ---- looking for the PC ----

    private void search() {
        while (running) {
            listener.state(State.SEARCHING, "");
            Connection c = open("127.0.0.1", true, 300);
            if (c == null) {
                Set<String> places = new LinkedHashSet<>();
                if (!typedAddress.isEmpty()) places.add(typedAddress);
                places.addAll(find());
                for (String place : places) if (running && (c = open(place, false, 1500)) != null) break;
            }
            if (c != null) {
                connection = c;
                c.run();
                // moved to the cable: that connection is already open
                while (running) {
                    while (switching && running) sleep(10);
                    Connection next = connection;
                    if (next == c || next == null) break;
                    c = next;
                    c.run();
                }
                connection = null;
            }
            sleep(700);
        }
    }

    /** Over WiFi, whether the cable has been plugged in. */
    private void watchCable() {
        while (running) {
            sleep(3000);
            Connection now = connection;
            if (now == null || !now.in || now.usb) continue;
            switching = true;
            Connection c = open("127.0.0.1", true, 300);
            if (c != null) {
                connection = c;
                now.close();
            }
            switching = false;
        }
    }

    private Set<String> find() {
        Set<String> found = new LinkedHashSet<>();
        try (DatagramSocket socket = new DatagramSocket()) {
            socket.setBroadcast(true);
            socket.setSoTimeout(500);
            byte[] question = "3DSTOUCH?".getBytes(StandardCharsets.US_ASCII);
            Set<InetAddress> to = new LinkedHashSet<>();
            for (NetworkInterface n : Collections.list(NetworkInterface.getNetworkInterfaces())) {
                if (!n.isUp() || n.isLoopback()) continue;
                for (InterfaceAddress a : n.getInterfaceAddresses())
                    if (a.getAddress() instanceof Inet4Address && a.getBroadcast() != null) to.add(a.getBroadcast());
            }
            to.add(InetAddress.getByName("255.255.255.255"));
            for (InetAddress a : to) {
                try {
                    socket.send(new DatagramPacket(question, question.length, a, PORT));
                } catch (IOException ignored) { // a network that is not there
                }
            }
            byte[] answer = new byte[256];
            long end = SystemClock.uptimeMillis() + 700;
            while (SystemClock.uptimeMillis() < end) {
                DatagramPacket p = new DatagramPacket(answer, answer.length);
                socket.receive(p);
                if (p.getLength() >= 25 && new String(answer, 0, 9, StandardCharsets.US_ASCII).equals("3DSTOUCH!"))
                    found.add(p.getAddress().getHostAddress());
            }
        } catch (SocketTimeoutException ignored) { // no more answers
        } catch (IOException ignored) { // no network
        }
        return found;
    }

    /** Connected and greeted, or null. */
    private Connection open(String host, boolean usb, int patience) {
        Socket socket = new Socket();
        try {
            socket.setTcpNoDelay(true);
            socket.connect(new InetSocketAddress(host, PORT), patience);
            // adb answers even when the PC's program is closed: then the greeting never comes
            socket.setSoTimeout(usb ? 1500 : 4000);
            byte[] text = name.getBytes(StandardCharsets.UTF_8);
            int size = Math.min(text.length, 60);
            ByteBuffer b = message(22 + size);
            b.put("3DSP".getBytes(StandardCharsets.US_ASCII)).put((byte) 1).put(id).put((byte) size).put(text, 0, size);
            socket.getOutputStream().write(b.array());
            Connection c = new Connection(socket, usb);
            c.greet();
            return c;
        } catch (IOException e) {
            try {
                socket.close();
            } catch (IOException ignored) {
            }
            return null;
        }
    }

    private final class Connection {
        final Socket socket;
        final boolean usb;
        final DataInputStream in_;
        final OutputStream out;
        final LinkedBlockingDeque<byte[]> queue = new LinkedBlockingDeque<>(512);
        volatile boolean in, closed;
        private String pc = "", pcName = "PC";
        private Thread writer;
        private byte[] data = new byte[256 * 1024];
        private int size;
        private volatile int delay;

        Connection(Socket socket, boolean usb) throws IOException {
            this.socket = socket;
            this.usb = usb;
            in_ = new DataInputStream(new BufferedInputStream(socket.getInputStream(), 64 * 1024));
            out = socket.getOutputStream();
        }

        char next() throws IOException {
            int type = in_.readUnsignedByte();
            size = Integer.reverseBytes(in_.readInt());
            if (size < 0 || size > 8 << 20) throw new IOException("size");
            if (size > data.length) data = new byte[size + size / 2];
            in_.readFully(data, 0, size);
            return (char) type;
        }

        void greet() throws IOException {
            if (next() != 'H' || size < 49) throw new IOException("greeting");
            pc = hex(Arrays.copyOfRange(data, 1, 17));
            pcName = new String(data, 49, size - 49, StandardCharsets.UTF_8);
            answer(data[0], Arrays.copyOfRange(data, 17, 49));
        }

        /** 0: in; 1: the code; 2: proof of the key kept from another time. */
        void answer(byte status, byte[] number) {
            if (status != 2) return;
            String key = saved.getString("key " + pc, "");
            byte[] proof = new byte[32]; // without the key: a wrong one, and the PC asks for the code
            if (key.length() == 64) {
                try {
                    Mac mac = Mac.getInstance("HmacSHA256");
                    mac.init(new SecretKeySpec(unhex(key), "HmacSHA256"));
                    proof = mac.doFinal(number);
                } catch (java.security.GeneralSecurityException ignored) {
                }
            }
            greeted = 2;
            send('R', proof);
        }

        private int greeted;

        void send(char type, byte[] body) {
            ByteBuffer b = message(5 + body.length);
            b.put((byte) type).putInt(body.length).put(body);
            if (!queue.offer(b.array())) close(); // the PC has stopped reading
        }

        void write() {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);
            try {
                while (!closed) out.write(queue.take());
            } catch (IOException | InterruptedException e) {
                close();
            }
        }

        /** Until it closes. */
        void run() {
            Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY);
            writer = new Thread(this::write, "send");
            writer.start();
            Thread pinging = new Thread(this::ping, "ping");
            pinging.start();
            Bitmap[] pictures = new Bitmap[3]; // drawn, waiting, being decoded
            int turn = 0;
            BitmapFactory.Options options = new BitmapFactory.Options();
            options.inMutable = true;
            options.inPreferredConfig = Bitmap.Config.ARGB_8888;
            options.inSampleSize = 1;
            if (greeted != 2 && !usb) listener.state(State.CODE, pcName);
            try {
                socket.setSoTimeout(0); // the code takes its time
                while (!closed) {
                    switch (next()) {
                        case 'H':
                            if (data[0] == 1) listener.state(State.CODE, pcName);
                            break;
                        case 'E':
                            listener.state(State.WRONG_CODE, pcName);
                            break;
                        case 'K':
                            if (size == 32) saved.edit().putString("key " + pc, hex(Arrays.copyOf(data, 32))).apply();
                            in = true;
                            socket.setSoTimeout(5000);
                            listener.state(State.CONNECTED, pcName);
                            break;
                        case 'P':
                            if (size >= 8) {
                                delay = (int) (SystemClock.uptimeMillis() - little(data, 0).getLong());
                                listener.delay(delay, usb);
                            }
                            break;
                        case 'F':
                            Bitmap old = pictures[turn];
                            options.inBitmap = old;
                            Bitmap picture;
                            try {
                                picture = BitmapFactory.decodeByteArray(data, 8, size - 8, options);
                            } catch (IllegalArgumentException e) { // another size
                                options.inBitmap = null;
                                picture = BitmapFactory.decodeByteArray(data, 8, size - 8, options);
                            }
                            if (picture != null) {
                                pictures[turn] = picture;
                                turn = (turn + 1) % pictures.length;
                                listener.picture(picture);
                            }
                            send('A', Arrays.copyOf(data, 4));
                            break;
                        default:
                            break;
                    }
                }
            } catch (IOException e) {
                close();
            }
            pinging.interrupt();
        }

        void ping() {
            while (!closed) {
                ByteBuffer b = message(10);
                b.putLong(SystemClock.uptimeMillis()).putShort((short) delay);
                send('P', b.array());
                Link.sleep(1000);
            }
        }

        void close() {
            closed = true;
            in = false;
            if (writer != null) writer.interrupt();
            try {
                socket.close();
            } catch (IOException ignored) {
            }
        }
    }

    // ---- bytes ----

    private static ByteBuffer message(int size) { return ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN); }
    private static ByteBuffer little(byte[] b, int at) { return ByteBuffer.wrap(b, at, b.length - at).order(ByteOrder.LITTLE_ENDIAN); }

    private static void sleep(long ms) {
        try {
            Thread.sleep(ms);
        } catch (InterruptedException ignored) { // asked to look again now
        }
    }

    private static String hex(byte[] b) {
        StringBuilder s = new StringBuilder();
        for (byte v : b) s.append(String.format("%02x", v & 255));
        return s.toString();
    }

    private static byte[] unhex(String s) {
        byte[] b = new byte[s.length() / 2];
        for (int i = 0; i < b.length; i++) b[i] = (byte) Integer.parseInt(s.substring(i * 2, i * 2 + 2), 16);
        return b;
    }
}
