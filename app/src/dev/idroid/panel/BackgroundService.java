// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.drawable.Icon;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;

/**
 * Keeps the app's process, and with it iOS, running while the app is not on the screen: a
 * foreground service with a quiet notification. Without it the system ended the process
 * soon after the user went elsewhere (seen on the Galaxy S24 Ultra), so iOS's timers and
 * notifications stopped, and the next visit booted iOS again. Started once a boot has the
 * system running, while the app is in the foreground (a background start is refused), and
 * stopped when the system ends: a failed boot, its end, a shut down or a device switch.
 *
 * With BACKGROUND_AUDIO on, it also holds the panel's speaker link while no panel is on the
 * screen, so that iOS is still heard, and once something plays there the notification has the
 * media controls. Without it, MainActivity ends the link as it leaves.
 */
public final class BackgroundService extends Service {
    static final String STOP_ON_REMOVE = "stopPhoneOnTaskRemoval";
    private static final String CHANNEL = "running";
    private static final int NOTIFICATION = 2;

    /** The preference: iPhone's and iPad's sound goes on while the panel is not on the screen. */
    static final String BACKGROUND_AUDIO = "background-audio";
    private static final String KEY = "key";  // a control's HID usage
    /** A sound shorter than this, such as a notification's, brings no media controls. */
    private static final int CONTROLS_AFTER_MS = 3000;
    /** A silence shorter than this, such as between two songs, is not a pause. */
    private static final int PAUSED_AFTER_MS = 1000;
    /** How long a control shows what it asked for: iOS's sound ends seconds after a pause. */
    private static final int ASKED_MS = 6000;

    private static volatile BackgroundService running;

    // The held link and its controls, on the main thread.
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Runnable update = this::updateControls;
    private AudioLink audio;
    private MediaSession session;  // from the first sound the held link plays
    private boolean playing;  // what the controls show

    static void start(Context c) {
        try {
            c.startForegroundService(new Intent(c, BackgroundService.class));
        } catch (RuntimeException e) {  // ForegroundServiceStartNotAllowedException, and the like
            Log.w("iDroid", "cannot keep iOS running in the background", e);
        }
    }

    /** The system has ended: the notification goes, and the process is no longer held. */
    static void stop() {
        BackgroundService s = running;
        if (s != null) s.stopSelf();
    }

    private static boolean audioWanted(Context c) {
        return Device.current(c).ios()
                && c.getSharedPreferences("panel", MODE_PRIVATE).getBoolean(BACKGROUND_AUDIO, false);
    }

    /** Takes over the link of a panel that leaves the screen. False: the caller ends it. */
    static boolean keepAudio(AudioLink link) {
        BackgroundService s = running;
        if (s == null || !audioWanted(s)) return false;
        s.audio = link;
        link.listen(new AudioLink.Listener() {
            @Override public void onPlaying() { s.main.post(s::audioChanged); }
            // iOS does not know of Android's focus and would play on unheard.
            @Override public void onFocusLost() {
                s.main.post(() -> s.tap(PanelLink.USAGE_PAUSE));
            }
        });
        s.audioChanged();
        return true;
    }

    /** The held link, for the panel that is back on the screen; null: there is none. */
    static AudioLink takeAudio() {
        BackgroundService s = running;
        return s == null ? null : s.releaseAudio();
    }

    /** The system is gone, or its sound is no longer wanted here. Any thread. */
    static void dropAudio() {
        BackgroundService s = running;
        if (s != null) s.main.post(s::endAudio);
    }

    /** A sound setting changed while the panel is away (main thread). */
    static void audioSettingsChanged() {
        BackgroundService s = running;
        if (s == null) return;
        if (!audioWanted(s)) s.endAudio();
        else if (s.audio != null) s.audio.reconnect();
        s.show();  // the service's type follows the setting
    }

    private AudioLink releaseAudio() {
        AudioLink link = audio;
        audio = null;
        main.removeCallbacks(update);
        if (link != null) link.listen(null);
        if (session != null) {
            session.release();
            session = null;
            getSystemService(NotificationManager.class).notify(NOTIFICATION, notification());
        }
        return link;
    }

    private void endAudio() {
        AudioLink link = releaseAudio();
        if (link != null) link.stop();
    }

    private void audioChanged() {
        if (audio == null) return;
        main.removeCallbacks(update);
        main.postDelayed(update, session == null ? CONTROLS_AFTER_MS : audio.playing() ? 0 : PAUSED_AFTER_MS);
    }

    private void updateControls() {
        if (audio != null) showControls(audio.playing());
    }

    private void showControls(boolean on) {
        playing = on;
        if (session == null) {
            if (!on) return;
            session = new MediaSession(this, "iDroid");
            session.setCallback(new MediaSession.Callback() {
                @Override public void onPlay() { tap(PanelLink.USAGE_PLAY); }
                @Override public void onPause() { tap(PanelLink.USAGE_PAUSE); }
                @Override public void onSkipToNext() { tap(PanelLink.USAGE_NEXT); }
                @Override public void onSkipToPrevious() { tap(PanelLink.USAGE_PREVIOUS); }
            }, main);
            session.setActive(true);
        }
        session.setPlaybackState(new PlaybackState.Builder()
                .setActions(PlaybackState.ACTION_PLAY | PlaybackState.ACTION_PAUSE | PlaybackState.ACTION_PLAY_PAUSE
                        | PlaybackState.ACTION_SKIP_TO_NEXT | PlaybackState.ACTION_SKIP_TO_PREVIOUS)
                .setState(playing ? PlaybackState.STATE_PLAYING : PlaybackState.STATE_PAUSED,
                        PlaybackState.PLAYBACK_POSITION_UNKNOWN, 1f)
                .build());
        getSystemService(NotificationManager.class).notify(NOTIFICATION, notification());
    }

    /** Presses one of iOS's media keys, while the panel is away. */
    private void tap(int usage) {
        if (audio == null) return;
        if (session != null && (usage == PanelLink.USAGE_PLAY || usage == PanelLink.USAGE_PAUSE)) {
            main.removeCallbacks(update);
            showControls(usage == PanelLink.USAGE_PLAY);
            main.postDelayed(update, ASKED_MS);
        }
        java.io.File panel = PanelLink.socketPath(this);
        new Thread(() -> {
            try {
                PanelLink.tap(panel, usage);
            } catch (java.io.IOException e) {
                Log.w("iDroid", "media key " + usage + " did not reach iOS", e);
            }
        }, "media-key").start();
    }

    private Notification.Action control(int icon, int label, int usage) {
        return new Notification.Action.Builder(Icon.createWithResource(this, icon), getString(label),
                PendingIntent.getService(this, usage, new Intent(this, BackgroundService.class).putExtra(KEY, usage),
                        PendingIntent.FLAG_IMMUTABLE)).build();
    }

    @Override
    protected void attachBaseContext(Context base) {
        super.attachBaseContext(AppLanguage.wrap(base));
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        int key = intent == null ? 0 : intent.getIntExtra(KEY, 0);
        if (key != 0) {
            if (running == this) tap(key);
            else stopSelf(startId);  // a control of a notification that has gone since
            return START_NOT_STICKY;
        }
        running = this;
        show();
        // Not restarted by the system: a new process has no system running until a boot.
        return START_NOT_STICKY;
    }

    private void show() {
        // Before Android 14 a service has the types the manifest gives it.
        if (Build.VERSION.SDK_INT < 34) startForeground(NOTIFICATION, notification());
        else startForeground(NOTIFICATION, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE
                | (audioWanted(this) ? ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK : 0));
    }

    private Notification notification() {
        CharSequence title = Device.current(this).words(getString(R.string.running_title));
        NotificationManager nm = getSystemService(NotificationManager.class);
        nm.createNotificationChannel(new NotificationChannel(CHANNEL, getString(R.string.running_channel),
                NotificationManager.IMPORTANCE_LOW));  // (MIN makes the system add a louder notice)
        PendingIntent open = PendingIntent.getActivity(this, 0,
                new Intent(this, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
                PendingIntent.FLAG_IMMUTABLE);
        Notification.Builder n = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_launcher_monochrome)
                .setContentTitle(title)
                .setContentText(getString(R.string.running_text))
                .setContentIntent(open)
                .setOngoing(true);
        if (session != null) {
            n.addAction(control(android.R.drawable.ic_media_previous, R.string.media_previous, PanelLink.USAGE_PREVIOUS));
            n.addAction(playing
                    ? control(android.R.drawable.ic_media_pause, R.string.media_pause, PanelLink.USAGE_PAUSE)
                    : control(android.R.drawable.ic_media_play, R.string.media_play, PanelLink.USAGE_PLAY));
            n.addAction(control(android.R.drawable.ic_media_next, R.string.media_next, PanelLink.USAGE_NEXT));
            n.setStyle(new Notification.MediaStyle().setMediaSession(session.getSessionToken())
                    .setShowActionsInCompactView(0, 1, 2));
        }
        return n.build();
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        // Settings has its own task. Removing it must never end the guest.
        if (rootIntent == null || !new android.content.ComponentName(this, MainActivity.class)
                .equals(rootIntent.getComponent()) || Device.current(this) != Device.PHONE
                || !getSharedPreferences("panel", MODE_PRIVATE).getBoolean(STOP_ON_REMOVE, false)) return;
        int removed = Kernel.generation();
        Context app = getApplicationContext();
        new Thread(() -> {
            synchronized (Kernel.class) {
                if (running != this || Kernel.generation() != removed
                        || Device.current(app) != Device.PHONE || DownloadService.running() || Installer.busy()
                        || !app.getSharedPreferences("panel", MODE_PRIVATE).getBoolean(STOP_ON_REMOVE, false)) return;
                // The callback can arrive after the user already reopened the panel.
                try {
                    android.app.ActivityManager am = app.getSystemService(android.app.ActivityManager.class);
                    for (android.app.ActivityManager.AppTask task : am.getAppTasks()) {
                        Intent base = task.getTaskInfo().baseIntent;
                        if (base == null || rootIntent.getComponent().equals(base.getComponent())) return;
                    }
                } catch (RuntimeException e) {
                    return;  // Cannot verify that the panel is gone.
                }
                // A reattached guest has no BootStats. Verify its live panel under the boot lock.
                if (Kernel.stats == null && !Kernel.panelAnswers(app)) return;
                if (new InstallJobs(Device.PHONE.home(app)).guestBusy()) return;
                Kernel.restart(app);  // stops and waits for disconnect, the next launch boots
            }
        }, "removed-panel").start();
    }

    @Override
    public void onDestroy() {
        if (running == this) running = null;
        AudioLink link = audio;
        audio = null;
        main.removeCallbacksAndMessages(null);
        if (link != null) link.stop();
        if (session != null) session.release();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
