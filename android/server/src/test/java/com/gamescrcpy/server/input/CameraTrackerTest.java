package com.gamescrcpy.server.input;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.gamescrcpy.protocol.Enums.TouchAction;
import com.gamescrcpy.protocol.Messages.CameraDelta;
import com.gamescrcpy.protocol.Messages.TouchFrame;
import com.gamescrcpy.protocol.Messages.TouchPoint;
import java.util.ArrayList;
import java.util.List;
import org.junit.jupiter.api.Test;

class CameraTrackerTest {
    private final TouchGeometry geometry = new TouchGeometry(7, 0, 1920, 1280);
    private final TouchPlanner planner = new TouchPlanner(0);
    private final List<String> events = new ArrayList<>();
    private final List<Integer> counts = new ArrayList<>();
    private final CameraTracker tracker = new CameraTracker(frame -> {
        final TouchPoint p = frame.points.get(0);
        events.add(p.action + " " + p.pointerId + " " + p.x + " " + p.y);
        final int count = planner.plan(frame, geometry, 100);
        for (int i = 0; i < count; i++) {
            counts.add(planner.event(i).pointerCount);
        }
    });

    private CameraDelta delta(double dx, double dy) {
        final CameraDelta d = new CameraDelta();
        d.videoSession = 7;
        d.anchorX = d.anchorY = 30000;
        d.left = d.top = 20000;
        d.right = d.bottom = 40000;
        d.dx = Math.round(dx * 4294967296.0 / 65535);
        d.dy = Math.round(dy * 4294967296.0 / 65535);
        return d;
    }

    @Test
    void handoffPreservesTheJoystickAndRemainingDiagonalDistance() {
        final TouchFrame stick = new TouchFrame();
        stick.videoSession = 7;
        stick.points.add(new TouchPoint(TouchAction.DOWN, 0, 5000, 50000, 65535));
        planner.plan(stick, geometry, 90);
        tracker.accept(delta(15000, -7500), geometry);
        final CameraDelta stop = delta(0, 0);
        stop.operation = 2;
        tracker.accept(stop, geometry);
        tracker.accept(stop, geometry);
        assertEquals(List.of("DOWN 22 30000 30000", "MOVE 22 40000 25000", "DOWN 23 30000 30000",
                "UP 22 40000 25000", "MOVE 23 35000 27500", "CANCEL 23 35000 27500"), events);
        assertEquals(List.of(2, 2, 3, 3, 2, 2), counts);
        assertEquals(1, planner.prepareCancelAll(101));
    }

    @Test
    void fractionalMovementIdleResetAndStaleSessions() {
        final CameraDelta d = delta(0.2, 0);
        tracker.accept(d, null);
        d.videoSession = 6;
        tracker.accept(d, geometry);
        assertTrue(events.isEmpty());
        d.videoSession = 7;
        for (int i = 0; i < 5; i++) {
            tracker.accept(d, geometry);
        }
        d.operation = 1;
        tracker.accept(d, geometry);
        tracker.accept(d, geometry);
        d.videoSession = 6;
        d.operation = 2;
        tracker.accept(d, geometry);
        assertEquals(List.of("DOWN 22 30000 30000", "MOVE 22 30001 30000", "DOWN 23 30000 30000",
                "UP 22 30001 30000"), events);
        tracker.clear();
        tracker.accept(delta(0, 1), geometry);
        assertEquals("DOWN 22 30000 30000", events.get(4));
    }

    @Test
    void invalidOrExtremeRequestsCannotRunUnbounded() {
        final CameraDelta d = delta(1, 0);
        d.left = 31000;
        tracker.accept(d, geometry);
        assertTrue(events.isEmpty());
        d.left = 20000;
        d.dx = Long.MAX_VALUE;
        tracker.accept(d, geometry);
        assertTrue(events.size() <= 50);
    }
}
