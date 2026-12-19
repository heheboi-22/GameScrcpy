package com.gamescrcpy.server.input;

import com.gamescrcpy.protocol.Enums.TouchAction;
import com.gamescrcpy.protocol.Messages.CameraDelta;
import com.gamescrcpy.protocol.Messages.TouchFrame;
import com.gamescrcpy.protocol.Messages.TouchPoint;
import java.util.function.Consumer;

final class CameraTracker {
    private static final double SCALE = 65535.0 / 4294967296.0;
    private static final int FIRST = 22;
    private static final int SECOND = 23;
    private final Consumer<TouchFrame> output;
    private final TouchFrame frame = new TouchFrame();
    private final TouchPoint point = new TouchPoint();
    private int active = -1;
    private double x;
    private double y;

    CameraTracker(Consumer<TouchFrame> output) {
        this.output = output;
        frame.points.add(point);
    }

    void clear() {
        active = -1;
    }

    void accept(CameraDelta delta, TouchGeometry geometry) {
        if (delta.operation == 2) {
            if (active >= 0 && frame.videoSession == delta.videoSession) {
                release();
            }
            return;
        }
        if (geometry == null || delta.videoSession != geometry.session()
                || delta.anchorX < delta.left || delta.anchorX > delta.right
                || delta.anchorY < delta.top || delta.anchorY > delta.bottom) {
            return;
        }
        if (active >= 0 && frame.videoSession != delta.videoSession) {
            release();
        }
        frame.videoSession = delta.videoSession;
        if (delta.operation == 1) {
            if (active >= 0 && (x != delta.anchorX || y != delta.anchorY)) {
                land(delta);
            }
            return;
        }
        if (active < 0 || x < delta.left || x > delta.right || y < delta.top || y > delta.bottom) {
            land(delta);
        }
        double dx = delta.dx * SCALE;
        double dy = delta.dy * SCALE;
        for (int swaps = 0; swaps <= 16; swaps++) {
            double fraction = 1;
            if (dx != 0) {
                fraction = Math.min(fraction, ((dx > 0 ? delta.right : delta.left) - x) / dx);
            }
            if (dy != 0) {
                fraction = Math.min(fraction, ((dy > 0 ? delta.bottom : delta.top) - y) / dy);
            }
            if (fraction > 0) {
                x = Math.max(delta.left, Math.min(delta.right, x + fraction * dx));
                y = Math.max(delta.top, Math.min(delta.bottom, y + fraction * dy));
                if (Math.round(x) != point.x || Math.round(y) != point.y || point.pointerId != active) {
                    emit(TouchAction.MOVE, active, x, y);
                }
            }
            if (fraction >= 1 || swaps == 16 || (fraction <= 0 && x == delta.anchorX && y == delta.anchorY)) {
                return;
            }
            dx *= 1 - fraction;
            dy *= 1 - fraction;
            land(delta);
        }
    }

    private void release() {
        emit(TouchAction.CANCEL, active, x, y);
        clear();
    }

    private void land(CameraDelta delta) {
        final int next = active == FIRST ? SECOND : FIRST;
        emit(TouchAction.DOWN, next, delta.anchorX, delta.anchorY);
        if (active >= 0) {
            emit(TouchAction.UP, active, x, y);
        }
        active = next;
        x = delta.anchorX;
        y = delta.anchorY;
    }

    private void emit(TouchAction action, int id, double px, double py) {
        point.action = action;
        point.pointerId = id;
        point.x = (int) Math.round(px);
        point.y = (int) Math.round(py);
        point.pressure = action == TouchAction.DOWN || action == TouchAction.MOVE ? 65535 : 0;
        output.accept(frame);
    }
}
