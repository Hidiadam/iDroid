// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

/** First usable Camera2 source for each guest lens, in Android's enumeration order. */
final class CameraSelection<T> {
    enum Request { INVENTORY, FRONT, BACK, WIDE, PREFER_WIDE }

    private final Request request;
    T front, back, wide;

    CameraSelection(Request request) { this.request = request; }

    boolean needs(boolean frontFacing, boolean hasWideZoom) {
        if (frontFacing) return front == null && (request == Request.FRONT || request == Request.INVENTORY);
        if (request == Request.FRONT) return false;
        if (request == Request.BACK) return back == null;
        if (request != Request.WIDE && back == null) return true;
        // A logical camera with sub-1x zoom need not be the first rear camera.
        return wide == null && hasWideZoom;
    }

    void add(T camera, boolean frontFacing, boolean hasWideZoom) {
        if (frontFacing) {
            if (front == null) front = camera;
        } else {
            if (back == null) back = camera;
            if (wide == null && hasWideZoom) wide = camera;
        }
    }

    boolean complete() {
        switch (request) {
            case INVENTORY: return front != null && back != null && wide != null;
            case FRONT: return front != null;
            case BACK: return back != null;
            default: return wide != null;
        }
    }

    T selected() {
        switch (request) {
            case FRONT: return front;
            case BACK: return back;
            case WIDE: return wide;
            case PREFER_WIDE: return wide != null ? wide : back;
            default: throw new IllegalStateException("inventory has no single camera");
        }
    }

    /**
     * Translates a guest zoom factor (>= 1x) relative to the selected Camera2 source's
     * baseline ratio (e.g., 0.6x for ultra-wide or 1.0x for main wide), clamped to the
     * camera's supported CONTROL_ZOOM_RATIO_RANGE. Returns baseZoom unchanged when no
     * guest zoom was requested, or null when hardware zoom is unavailable.
     */
    static Float effectiveZoomRatio(Float baseZoom, Float guestZoom, Float minZoom, Float maxZoom) {
        if (guestZoom == null) return baseZoom;
        if (minZoom == null || maxZoom == null || maxZoom < minZoom || maxZoom <= 0f) return baseZoom;
        if (!Float.isFinite(guestZoom) || guestZoom <= 0f) return baseZoom;
        float base = baseZoom != null && Float.isFinite(baseZoom) && baseZoom > 0f ? baseZoom : 1.0f;
        float target = base * guestZoom;
        return Math.max(minZoom, Math.min(maxZoom, target));
    }

    /**
     * Maximum guest zoom factor (relative to the source's baseline ratio) that Camera2 can
     * satisfy optically/in-hardware. Returns 1.0f when Camera2 zoom is unavailable.
     */
    static float maxGuestZoom(Float baseZoom, Float minZoom, Float maxZoom) {
        if (minZoom == null || maxZoom == null || maxZoom < minZoom || maxZoom <= 0f) return 1.0f;
        float base = baseZoom != null && Float.isFinite(baseZoom) && baseZoom > 0f ? baseZoom : 1.0f;
        float relativeMax = maxZoom / base;
        return Float.isFinite(relativeMax) && relativeMax > 1.0f ? relativeMax : 1.0f;
    }

    /**
     * Maximum video frame rate to advertise to the guest for a lens: 60 when the phone has
     * headroom, the preview stream's minimum frame duration supports 60 fps (<= 17 ms), any
     * paired non-JPEG YUV still stream also supports 60 fps (<= 17 ms), and Camera2 exposes
     * an AE target FPS range with an upper bound of 60 fps; otherwise 30.
     * Pass pairedYuvStillMinFrameDurationNs = 0 when there is no separate YUV still stream
     * (e.g., preview-only or JPEG still output, which is not part of the repeating preview).
     */
    static int advertisedMaxFrameRate(boolean constrainedMemory, int[] lowers, int[] uppers,
                                      long previewMinFrameDurationNs,
                                      long pairedYuvStillMinFrameDurationNs) {
        if (constrainedMemory) return 30;
        if (previewMinFrameDurationNs <= 0 || previewMinFrameDurationNs > 17_000_000L) return 30;
        if (pairedYuvStillMinFrameDurationNs < 0 || pairedYuvStillMinFrameDurationNs > 17_000_000L) return 30;
        if (lowers == null || uppers == null || lowers.length != uppers.length) return 30;
        for (int i = 0; i < uppers.length; i++) {
            if (lowers[i] > 0 && uppers[i] >= lowers[i] && uppers[i] == 60) return 60;
        }
        return 30;
    }

    /**
     * Returns the rear Camera2 source that supplies live frames for "Back Camera" under the
     * current Prefer Ultra Wide setting so capability advertisement matches open().
     */
    static <T> T rearCapabilitySource(boolean preferWide, T back, T wide) {
        return preferWide && wide != null ? wide : back;
    }

    /**
     * Selects the best Camera2 AE target FPS range index with upper == 60 when the guest
     * explicitly requests 60 fps (requestedMax == 60). Returns -1 for lower or intermediate
     * limits (such as 30 or 50 fps) so Camera2 never exceeds the guest's explicit maximum.
     */
    static int selectFpsRangeIndex(int[] lowers, int[] uppers, int requestedMin, int requestedMax) {
        if (requestedMax != 60) return -1;
        if (lowers == null || uppers == null || lowers.length != uppers.length) return -1;
        int minReq = requestedMin > 0 ? Math.min(requestedMin, 60) : 15;
        int best = -1;
        int bestLowerPenalty = Integer.MAX_VALUE;
        for (int i = 0; i < lowers.length; i++) {
            int lo = lowers[i], hi = uppers[i];
            if (lo <= 0 || hi < lo || hi != 60) continue;
            // Prefer an exact match on lower, else the closest lower
            // (favoring lower <= minReq so exposure can still adapt slightly if exact match is absent).
            int lowerPenalty;
            if (lo == minReq) {
                lowerPenalty = 0;
            } else if (lo < minReq) {
                lowerPenalty = (minReq - lo);
            } else {
                lowerPenalty = (lo - minReq) + 500;
            }
            if (best < 0 || lowerPenalty < bestLowerPenalty) {
                best = i;
                bestLowerPenalty = lowerPenalty;
            }
        }
        return best;
    }
}
