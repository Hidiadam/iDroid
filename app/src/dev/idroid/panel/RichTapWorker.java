// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.util.concurrent.Executor;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Consumer;

/**
 * The executor a vendor's HapticPlayer sends its vibrations from. What Android's vibrator
 * service throws at one arrives on that executor's thread, past every catch of the caller's,
 * and an exception nothing handles there ends the app and every iOS process with it (#2181).
 * This handles it on that thread, and on no other, so that Android's own effects can play
 * from then on.
 */
final class RichTapWorker implements Thread.UncaughtExceptionHandler {
    private final Executor worker;  // null where the player's was not found: nothing to guard
    private final Consumer<Throwable> report;
    private final AtomicBoolean failed = new AtomicBoolean();

    /** The report is of the first failure only, and made on the worker's thread. */
    RichTapWorker(Executor worker, Consumer<Throwable> report) {
        this.worker = worker;
        this.report = report;
    }

    /**
     * To call before each call that the player queues. The executor has one thread, which ends
     * with what a task throws, and its successor starts without a handler: queued ahead of the
     * player's task, this runs on whichever thread runs that one.
     */
    void arm() {
        if (worker != null) worker.execute(() -> Thread.currentThread().setUncaughtExceptionHandler(this));
    }

    /** Whether a call of the player's has thrown on the worker. */
    boolean failed() { return failed.get(); }

    @Override
    public void uncaughtException(Thread t, Throwable e) {
        // What the caller's own catch takes from the player. Anything else (an
        // OutOfMemoryError) is not the player's failure and ends the app as before.
        if (!(e instanceof RuntimeException) && !(e instanceof LinkageError)) {
            t.getThreadGroup().uncaughtException(t, e);
            return;
        }
        // One report, also where the thread that replaced a failed one fails while that one
        // is still here.
        if (failed.compareAndSet(false, true)) report.accept(e);
    }
}
