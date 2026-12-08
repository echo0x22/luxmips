package org.luxmips.cast;

import android.app.*;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;

import java.util.UUID;

/** Foreground service that owns a running share: it takes the connected Session from
 * CaptureActivity by its one-time token, runs ProjectionEncoder on a worker and shows the
 * notification with Stop. An offered session that is not taken within 10 s is closed. */
public final class CaptureService extends Service {
    static final String STOP = "org.luxmips.cast.STOP";
    private static final String CHANNEL = "projection";
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    // Android returns projection consent to an Activity. Transfer the connected client once.
    static final class Session implements Lxc2Client.Events {
        Lxc2Client client;
        volatile ProjectionEncoder encoder;
        volatile boolean closed;
        private boolean displayed;
        final String token = UUID.randomUUID().toString();
        @Override public void onIdr() {
            ProjectionEncoder e = encoder;
            if (e != null) e.requestKeyFrame();
        }
        @Override public void onShown(long ptsUs) {
            if (!displayed) { displayed = true; Log.i("LuxCast", "Projector displayed the first frame"); }
        }
        @Override public void onClosed(String reason) {
            closed = true;
            ProjectionEncoder e = encoder;
            if (e != null) e.stop();
        }
    }
    private static Session pending;
    private static volatile CaptureService active;
    private Session session;
    private volatile boolean stopping;

    static synchronized void offer(Session value) {
        if (pending != null) pending.client.close();
        pending = value;
        MAIN.postDelayed(() -> {
            synchronized (CaptureService.class) {
                if (pending == value) { pending = null; value.client.close(); }
            }
        }, 10000);
    }
    static synchronized Session take(String token) {
        if (pending == null || !pending.token.equals(token)) return null;
        Session value = pending;
        pending = null;
        return value;
    }
    static boolean isActive() { return active != null; }

    @Override public IBinder onBind(Intent ignored) { return null; }

    @Override public int onStartCommand(Intent request, int flags, int startId) {
        if (request == null || STOP.equals(request.getAction())) {
            stopCurrent(); return START_NOT_STICKY;
        }
        NotificationManager nm = getSystemService(NotificationManager.class);
        nm.createNotificationChannel(new NotificationChannel(CHANNEL, Texts.get(Texts.CHANNEL), NotificationManager.IMPORTANCE_LOW));
        Intent stop = new Intent(this, CaptureService.class).setAction(STOP);
        PendingIntent action = PendingIntent.getService(this, 1, stop, PendingIntent.FLAG_IMMUTABLE);
        Notification notification = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.ic_menu_share)
                .setContentTitle("LuxMIPS")
                .setContentText(Texts.get(Texts.NOTIF))
                .setOngoing(true)
                .addAction(new Notification.Action.Builder(null, Texts.get(Texts.STOP), action).build()).build();
        try {
            // startForegroundService() obliges this call even for a request that is then dropped:
            // a service stopped before it crashes the app.
            startForeground(7330, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION);
            if (session != null) return START_NOT_STICKY;
            session = take(request.getStringExtra("ticket"));
            Intent grant = request.getParcelableExtra("grant", Intent.class);
            if (session == null || grant == null || session.closed) { stopCurrent(); return START_NOT_STICKY; }
            MediaProjection projection = getSystemService(MediaProjectionManager.class)
                    .getMediaProjection(Activity.RESULT_OK, grant);
            if (projection == null) { stopCurrent(); return START_NOT_STICKY; }
            boolean audio = request.getBooleanExtra("audio", false);
            ProjectionEncoder encoder = new ProjectionEncoder(this, projection, session.client, audio);
            session.encoder = encoder;
            active = this;
            if (session.closed) encoder.stop();
            new Thread(() -> {
                try { encoder.run(); }
                catch (Exception e) {
                    if (!stopping) Log.w("LuxCast", "Projection ended", e);
                } finally { MAIN.post(this::stopCurrent); }
            }, "luxcast-projection").start();
        } catch (RuntimeException e) {
            Log.w("LuxCast", "Android declined projection: " + e.getClass().getSimpleName());
            stopCurrent();
        }
        return START_NOT_STICKY;
    }

    private void stopCurrent() {
        stopping = true;
        if (session != null) {
            if (session.encoder != null) session.encoder.stop(); else session.client.close();
        }
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }

    @Override public void onDestroy() {
        if (active == this) active = null;
        if (session != null) {
            if (session.encoder != null) session.encoder.stop(); else session.client.close();
        }
        super.onDestroy();
    }
}
