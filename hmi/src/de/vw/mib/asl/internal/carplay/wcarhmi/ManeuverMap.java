package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * D-097: Apple's maneuver type (iAP2 0x5202) -> the cluster's maneuver descriptor {main element, direction}.
 * Main elements are the car's own DSINavigation MANEUVERELEMENTELEMENT_* values; a direction is 256 steps per turn,
 * counter-clockwise from straight on (0 straight, 64 left, 128 back, 192 right). Pure, host-tested.
 */
final class ManeuverMap {
    static final int NO_INFO = 1, DESTINATION = 3, FOLLOW = 11, CHANGE = 12, TURN = 13, EXIT_RIGHT = 15, EXIT_LEFT = 16,
            FORK = 19, ROUNDABOUT_RHT = 21, ROUNDABOUT_LHT = 22, UTURN = 25, LEAVE_ROUNDABOUT_RHT = 26, LEAVE_ROUNDABOUT_LHT = 27;
    static final int STRAIGHT = 0, SLIGHT_LEFT = 32, LEFT = 64, SHARP_LEFT = 96, BACK = 128, SHARP_RIGHT = 160, RIGHT = 192,
            SLIGHT_RIGHT = 224;
    static final int NO_ANGLE = -32768;

    private ManeuverMap() {
    }

    /** type = iAP2 maneuver type (-1 = its details have not arrived), leftTraffic, angle = exit angle in degrees, right positive */
    static int[] map(int type, boolean leftTraffic, int angle) {
        switch (type) {
            case 1: case 20:
                return m(TURN, LEFT);
            case 2: case 21:
                return m(TURN, RIGHT);
            case 3:
                return m(TURN, STRAIGHT);
            case 4: case 18: case 26:
                return m(UTURN, BACK);
            case 5: case 11: case 15: case 16: case 17:
                return m(FOLLOW, STRAIGHT);
            case 6:
                return round(leftTraffic, hasAngle(angle) ? sixteenth(angle) : STRAIGHT);
            case 7:
                return m(leftTraffic ? LEAVE_ROUNDABOUT_LHT : LEAVE_ROUNDABOUT_RHT, hasAngle(angle) ? sixteenth(angle) : STRAIGHT);
            case 8:
                return hasAngle(angle) && angle != 0 ? exit(angle < 0) : exit(leftTraffic);
            case 9:
                return m(TURN, hasAngle(angle) ? eighth(angle) : leftTraffic ? SLIGHT_LEFT : SLIGHT_RIGHT);
            case 10: case 12: case 27:
                return m(DESTINATION, STRAIGHT);
            case 13:
                return m(FORK, SLIGHT_LEFT);
            case 14:
                return m(FORK, SLIGHT_RIGHT);
            case 19:
                return round(leftTraffic, BACK);
            case 22:
                return exit(true);
            case 23:
                return exit(false);
            case 24:
                return m(DESTINATION, LEFT);
            case 25:
                return m(DESTINATION, RIGHT);
            case 47:
                return m(TURN, SHARP_LEFT);
            case 48:
                return m(TURN, SHARP_RIGHT);
            case 49:
                return m(TURN, SLIGHT_LEFT);
            case 50:
                return m(TURN, SLIGHT_RIGHT);
            case 51:
                return m(CHANGE, STRAIGHT);
            case 52:
                return m(CHANGE, SLIGHT_LEFT);
            case 53:
                return m(CHANGE, SLIGHT_RIGHT);
            default:
                break;
        }
        if (type >= 28 && type <= 46) {
            return round(leftTraffic, hasAngle(angle) ? sixteenth(angle) : exitGuess(type - 27, leftTraffic));
        }
        return m(NO_INFO, STRAIGHT);
    }

    /** the exit number shown with a roundabout, 0 = none */
    static int roundaboutExit(int type) {
        return type >= 28 && type <= 46 ? type - 27 : 0;
    }

    private static int[] m(int e, int d) {
        return new int[]{e, d};
    }

    private static int[] round(boolean leftTraffic, int d) {
        return m(leftTraffic ? ROUNDABOUT_LHT : ROUNDABOUT_RHT, d);
    }

    private static int[] exit(boolean left) {
        return left ? m(EXIT_LEFT, SLIGHT_LEFT) : m(EXIT_RIGHT, SLIGHT_RIGHT);
    }

    private static boolean hasAngle(int a) {
        return a >= -180 && a <= 180;
    }

    private static int sixteenth(int angle) {
        return quantise(angle, 16);
    }

    private static int eighth(int angle) {
        return quantise(angle, 32);
    }

    private static int quantise(int angle, int step) {
        int raw = -angle * 256 / 360;                        // right is positive for the phone, clockwise = falling here
        raw = (raw + 256) % 256;
        return (raw + step / 2) / step * step % 256;
    }

    /** a four-way roundabout, met in driving order */
    private static int exitGuess(int n, boolean leftTraffic) {
        if (n == 1) {
            return leftTraffic ? LEFT : RIGHT;
        }
        if (n == 2) {
            return STRAIGHT;
        }
        if (n == 3) {
            return leftTraffic ? RIGHT : LEFT;
        }
        return BACK;
    }
}
