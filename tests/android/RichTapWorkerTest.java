// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import java.util.ArrayList;
import java.util.List;
import java.util.Queue;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * A player that only queues its calls on one thread of its own, where they throw (#2181), must
 * cost the taps their vendor effect and not the app its process.
 */
public final class RichTapWorkerTest {
    /** What reached the handler of the whole process: on Android, the end of the app. */
    private static final Queue<Throwable> fatal = new ConcurrentLinkedQueue<>();

    // The player's side: an executor of one thread like the vendor's, with its default names.
    private final List<Thread> threads = new ArrayList<>();
    private final ExecutorService executor = Executors.newSingleThreadExecutor(r -> {
        Thread t = Executors.defaultThreadFactory().newThread(r);
        t.setDaemon(true);  // a failed test ends without the player's end()
        synchronized (threads) { threads.add(t); }
        return t;
    });
    private final AtomicInteger started = new AtomicInteger();
    private volatile Throwable thrown;  // what the vibrator service answers a start with, if not null

    // The caller's side, as RichTapHaptics.tap() has it.
    private final AtomicInteger reports = new AtomicInteger();
    private final RichTapWorker guard = new RichTapWorker(executor, e -> reports.incrementAndGet());
    private int fallbacks;

    private void start() {
        Throwable t = thrown;
        executor.execute(() -> {
            if (t instanceof Error) throw (Error) t;
            if (t != null) throw (RuntimeException) t;
            started.incrementAndGet();
        });
    }

    private void tap() {
        if (guard.failed()) {
            fallbacks++;
            return;
        }
        guard.arm();
        start();
    }

    /** Until the player's queue is empty and every thread of its has ended, with its handler called. */
    private void end() throws InterruptedException {
        executor.shutdown();
        if (!executor.awaitTermination(2, TimeUnit.SECONDS)) throw new AssertionError("player still busy");
        List<Thread> all;
        synchronized (threads) { all = new ArrayList<>(threads); }
        for (Thread t : all) t.join();
    }

    private void expect(String what, int started, int reports, int fallbacks, boolean failed) {
        if (!fatal.isEmpty()) throw new AssertionError(what + ": reached the default handler: " + fatal);
        if (this.started.get() != started || this.reports.get() != reports || this.fallbacks != fallbacks
                || guard.failed() != failed)
            throw new AssertionError(what + ": " + this.started + " started, " + this.reports + " reports, "
                    + this.fallbacks + " fallbacks, failed " + guard.failed());
    }

    private static void working() throws InterruptedException {
        RichTapWorkerTest t = new RichTapWorkerTest();
        for (int i = 0; i < 3; i++) t.tap();
        t.end();
        t.expect("working player", 3, 0, 0, false);
    }

    private static void failing() throws InterruptedException {
        RichTapWorkerTest t = new RichTapWorkerTest();
        t.tap();
        t.thrown = new NullPointerException("from the vibrator service");
        t.tap();
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(2);
        // (The worker marks the failure, then reports it: both are waited for.)
        while ((!t.guard.failed() || t.reports.get() == 0) && fatal.isEmpty() && System.nanoTime() < deadline)
            Thread.sleep(1);
        t.expect("failing start", 1, 1, 0, true);
        // The next taps are Android's own, and nothing more is queued for the player.
        t.thrown = null;
        t.tap();
        t.tap();
        t.end();
        t.expect("after the failure", 1, 1, 2, true);
    }

    /** Taps queued behind the failing one run on the thread that replaced its thread. */
    private static void queued() throws InterruptedException {
        RichTapWorkerTest t = new RichTapWorkerTest();
        CountDownLatch gate = new CountDownLatch(1);
        t.executor.execute(() -> {
            try { gate.await(); } catch (InterruptedException e) { throw new AssertionError(e); }
        });
        t.thrown = new NullPointerException("from the vibrator service");
        for (int i = 0; i < 3; i++) t.tap();
        gate.countDown();
        t.end();
        t.expect("queued starts", 0, 1, 0, true);
        if (t.threads.size() < 3) throw new AssertionError(t.threads.size() + " threads");
    }

    /** Not the player's failures: those end the app as they did. */
    private static void unrelated() throws InterruptedException {
        RichTapWorkerTest t = new RichTapWorkerTest();
        Error error = new OutOfMemoryError("on the worker");
        t.thrown = error;
        t.tap();
        t.end();
        RuntimeException other = new IllegalStateException("on another thread");
        Thread elsewhere = new Thread(() -> { throw other; });
        elsewhere.start();
        elsewhere.join();
        if (fatal.size() != 2 || !fatal.contains(error) || !fatal.contains(other))
            throw new AssertionError("unrelated failures were kept from the default handler: " + fatal);
        fatal.clear();
        t.expect("unrelated failures", 0, 0, 0, false);
    }

    public static void main(String[] args) throws InterruptedException {
        Thread.UncaughtExceptionHandler before = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, e) -> fatal.add(e));
        try {
            working();
            failing();
            queued();
            unrelated();
        } finally {
            Thread.setDefaultUncaughtExceptionHandler(before);  // a failed check is reported as usual
        }
        // Where the player's executor was not found there is nothing to guard.
        RichTapWorker none = new RichTapWorker(null, e -> { throw new AssertionError(e); });
        none.arm();
        if (none.failed()) throw new AssertionError("failed without a worker");
        System.out.println("RichTapWorker OK");
    }
}
