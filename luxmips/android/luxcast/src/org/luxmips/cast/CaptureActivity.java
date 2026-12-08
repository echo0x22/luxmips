package org.luxmips.cast;

import android.Manifest;
import android.app.*;
import android.content.*;
import android.content.pm.PackageManager;
import android.media.projection.MediaProjectionManager;
import android.os.Bundle;
import android.text.InputType;
import android.util.Base64;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.TextView;

import java.io.IOException;
import java.net.InetAddress;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.FutureTask;
import java.security.SecureRandom;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Entry point, from the launcher or the Morphe picker row (which may name a receiver in the
 * PEER_ID extra): find a receiver, connect and pair, ask for the optional permissions and the
 * projection consent, then hand the connected client to CaptureService. While a share runs,
 * opening the app offers Stop instead. */
public final class CaptureActivity extends Activity {
    private static final int PERMISSIONS = 31, SHARE = 32;
    private final CaptureService.Session session = new CaptureService.Session();
    private volatile CountDownLatch awaitingPin;
    private volatile boolean away;
    private boolean handedOff, failed;
    // Main thread only. The system can recreate the activity behind its permission and sharing
    // dialogs; their results then reach an instance that has not connected or asked yet.
    private boolean connected, asked;
    private TextView status;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        setTitle("LuxMIPS");
        status = new TextView(this);
        status.setPadding(32, 32, 32, 32);
        setContentView(status);
        if (CaptureService.isActive()) {
            new AlertDialog.Builder(this).setMessage(Texts.get(Texts.STOP_Q))
                    .setNegativeButton(Texts.get(Texts.KEEP), (d, w) -> finish())
                    .setPositiveButton(Texts.get(Texts.STOP), (d, w) -> {
                        startService(new Intent(this, CaptureService.class).setAction(CaptureService.STOP)); finish();
                    }).setOnCancelListener(d -> finish()).show();
            return;
        }
        status.setText(Texts.get(Texts.LOOKING));
        new Thread(() -> {
            try {
                List<Lxc2Client.Receiver> found = discover();
                runOnUiThread(() -> {
                    if (away || isFinishing()) return;
                    if (found.isEmpty()) { fail(Texts.get(Texts.NONE)); return; }
                    String selected = getIntent().getStringExtra("org.luxmips.cast.PEER_ID");
                    if (selected != null && selected.matches("[0-9a-f]{32}")) {
                        for (Lxc2Client.Receiver peer : found) if (selected.equals(peer.id)) { connect(peer); return; }
                        fail(Texts.get(Texts.LEFT)); return;
                    }
                    if (found.size() == 1) { connect(found.get(0)); return; }
                    String[] names = new String[found.size()];
                    for (int n = 0; n < names.length; n++) names[n] = found.get(n).name;
                    new AlertDialog.Builder(this).setTitle(Texts.get(Texts.CHOOSE)).setItems(names, (d, w) -> connect(found.get(w)))
                            .setOnCancelListener(d -> finish()).show();
                });
            } catch (Exception e) { fail(Texts.get(Texts.DISCOVER_FAIL) + " " + detail(e)); }
        }, "luxcast-discovery").start();
    }

    private static List<Lxc2Client.Receiver> discover() throws IOException {
        List<Lxc2Client.Receiver> peers = Lxc2Client.discover(1200);
        if (!peers.isEmpty()) return peers;
        // Some Wi-Fi access points filter broadcasts while local mDNS and unicast still work.
        FutureTask<Set<InetAddress>> resolve = new FutureTask<>(() -> {
            Set<InetAddress> local = new HashSet<>();
            for (InetAddress host : InetAddress.getAllByName("luxmips.local"))
                if (host instanceof java.net.Inet4Address) local.add(host);
            return local;
        });
        Thread dns = new Thread(resolve, "luxcast-local-name");
        dns.setDaemon(true);
        dns.start();
        try {
            Set<InetAddress> local = resolve.get(2, TimeUnit.SECONDS);
            if (!local.isEmpty()) return Lxc2Client.discover(local, 700);
        } catch (java.util.concurrent.TimeoutException | java.util.concurrent.ExecutionException ignored) {
        } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        finally { resolve.cancel(true); }
        return peers;
    }

    private static String detail(Exception e) {
        String m = e.getMessage();
        return m == null ? e.getClass().getSimpleName() : Texts.error(m);
    }

    private void connect(Lxc2Client.Receiver receiver) {
        status.setText(Texts.format(Texts.CONNECTING, receiver.name));
        SharedPreferences prefs = getSharedPreferences("paired", MODE_PRIVATE);
        String id = prefs.getString("client", null);
        if (id == null) {
            byte[] fresh = new byte[16]; new SecureRandom().nextBytes(fresh);
            id = Base64.encodeToString(fresh, Base64.NO_WRAP);
            if (!prefs.edit().putString("client", id).commit()) { fail(Texts.get(Texts.SAVE_ID)); return; }
        }
        session.client = new Lxc2Client(Base64.decode(id, Base64.NO_WRAP), android.os.Build.MODEL,
                new Lxc2Client.PairStore() {
                    public byte[] load(String sid) {
                        String s = prefs.getString("peer-" + sid, null);
                        return s == null ? null : Base64.decode(s, Base64.NO_WRAP);
                    }
                    public void save(String sid, byte[] value) {
                        if (!prefs.edit().putString("peer-" + sid, Base64.encodeToString(value, Base64.NO_WRAP)).commit())
                            throw new IllegalStateException("Could not save pairing");
                    }
                }, session);
        new Thread(() -> {
            try {
                session.client.connect(receiver, this::pin);
                runOnUiThread(() -> {
                    if (away || isFinishing()) return;
                    connected = true;
                    // Both are optional: without the first there is no playback audio, without the
                    // second Android hides the notification that carries Stop. Sharing starts either way.
                    List<String> missing = new ArrayList<>();
                    for (String p : new String[]{Manifest.permission.RECORD_AUDIO, Manifest.permission.POST_NOTIFICATIONS})
                        if (checkSelfPermission(p) != PackageManager.PERMISSION_GRANTED) missing.add(p);
                    if (missing.isEmpty()) askProjection();
                    else requestPermissions(missing.toArray(new String[0]), PERMISSIONS);
                });
            } catch (Exception e) { fail(Texts.get(Texts.CONNECT_FAIL) + " " + detail(e)); }
        }, "luxcast-connect").start();
    }

    private String pin(String name) throws IOException {
        final CountDownLatch done = new CountDownLatch(1);
        final String[] answer = new String[1];
        awaitingPin = done;
        if (away) throw new IOException("Canceled");
        runOnUiThread(() -> {
            if (away || isFinishing()) { done.countDown(); return; }
            EditText field = new EditText(this);
            field.setSingleLine(true); field.setInputType(InputType.TYPE_CLASS_NUMBER);
            field.setFilters(new android.text.InputFilter[]{new android.text.InputFilter.LengthFilter(6)});
            field.setImeOptions(EditorInfo.IME_ACTION_DONE);
            AlertDialog dialog = new AlertDialog.Builder(this).setTitle(Texts.format(Texts.PAIR_TITLE, name))
                    .setMessage(Texts.get(Texts.PAIR_MSG)).setView(field)
                    .setNegativeButton(Texts.get(Texts.CANCEL), (d, w) -> done.countDown())
                    .setPositiveButton(Texts.get(Texts.PAIR), null).setOnCancelListener(d -> done.countDown()).create();
            dialog.setOnShowListener(d -> {
                Runnable submit = () -> {
                    String p = field.getText().toString();
                    if (!p.matches("[0-9]{6}")) { field.setError(Texts.get(Texts.SIX)); return; }
                    answer[0] = p; done.countDown(); dialog.dismiss();
                };
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> submit.run());
                field.setOnEditorActionListener((v, action, event) -> {
                    if (action != EditorInfo.IME_ACTION_DONE) return false;
                    submit.run(); return true;
                });
            });
            dialog.show();
        });
        try {
            if (!done.await(80, TimeUnit.SECONDS) || answer[0] == null) throw new IOException("Pairing canceled or expired");
            return answer[0];
        } catch (InterruptedException e) { Thread.currentThread().interrupt(); throw new IOException("Pairing interrupted", e); }
        finally { awaitingPin = null; }
    }

    @Override public void onRequestPermissionsResult(int request, String[] permissions, int[] result) {
        super.onRequestPermissionsResult(request, permissions, result);
        if (request == PERMISSIONS && !away) askProjection();
    }
    private void askProjection() {
        if (away || failed || !connected) return;
        status.setText(Texts.get(Texts.CHOOSE_SHARE));
        try {
            asked = true;
            startActivityForResult(getSystemService(MediaProjectionManager.class).createScreenCaptureIntent(), SHARE);
        } catch (RuntimeException e) { fail(Texts.get(Texts.UNAVAILABLE)); }
    }
    @Override protected void onActivityResult(int request, int code, Intent data) {
        super.onActivityResult(request, code, data);
        if (request != SHARE || away || !asked) return;
        if (code != RESULT_OK || data == null) { finish(); return; }
        if (session.closed) { fail(Texts.get(Texts.DISCONNECTED)); return; }
        CaptureService.offer(session);
        try {
            startForegroundService(new Intent(this, CaptureService.class)
                    .putExtra("ticket", session.token).putExtra("grant", data)
                    .putExtra("audio", checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED));
            handedOff = true;
            finish();
        } catch (RuntimeException e) { fail(Texts.get(Texts.START_FAIL)); }
    }
    private void fail(String message) {
        runOnUiThread(() -> {
            if (away || failed || isFinishing()) return;
            failed = true;
            if (session.client != null) session.client.close();
            status.setText(message);
            new AlertDialog.Builder(this).setTitle("LuxMIPS").setMessage(message)
                    .setPositiveButton(Texts.get(Texts.CLOSE), (d, w) -> finish()).setOnCancelListener(d -> finish()).show();
        });
    }
    @Override protected void onDestroy() {
        away = true;
        CountDownLatch p = awaitingPin;
        if (p != null) p.countDown();
        if (!handedOff && session.client != null) session.client.close();
        super.onDestroy();
    }
}
