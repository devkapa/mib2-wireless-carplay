package de.vw.mib.asl.internal.carplay.wcarhmi;

/**
 * D-100: the phone's lanes ("position,status,highlight,angle/angle;..." from iap2btd) as rows of the car's lane list
 * (ASL 742): direction in 1/256 turns counted to the left, the other arrows of the lane as side streets (one character
 * each), and how far the lane is recommended. No car types: host-tested.
 */
final class LaneRows {
    static final int UNKNOWN = 255;

    static final class Row {
        int pos, direction = UNKNOWN, advice;       // advice 0 no, 1 usable, 2 best - the same steps on both sides
        String sides = "";
    }

    private LaneRows() {
    }

    /** no rows when there are none, when a lane cannot be read or when nothing would be drawn */
    static Row[] parse(String text) {
        Row[] r = new Row[count(text, ';')];
        boolean arrows = false;
        try {
            int from = 0;
            for (int i = 0; i < r.length; i++) {
                int to = end(text, ';', from);
                Row x = lane(text.substring(from, to));
                from = to + 1;
                arrows |= x.direction != UNKNOWN || x.sides.length() > 0;
                int at = i;                         // left to right
                while (at > 0 && r[at - 1].pos >= x.pos) {
                    if (r[at - 1].pos == x.pos) {
                        return new Row[0];
                    }
                    r[at] = r[at - 1];
                    at--;
                }
                r[at] = x;
            }
        } catch (RuntimeException e) {
            return new Row[0];
        }
        return arrows ? r : new Row[0];
    }

    private static Row lane(String s) {
        int a = s.indexOf(','), b = s.indexOf(',', a + 1), c = s.indexOf(',', b + 1);
        Row x = new Row();
        x.pos = Integer.parseInt(s.substring(0, a));
        int status = Integer.parseInt(s.substring(a + 1, b));
        x.direction = direction(Integer.parseInt(s.substring(b + 1, c)));
        String angles = s.substring(c + 1);
        int n = count(angles, '/');
        int[] d = new int[n];
        int from = 0;
        for (int i = 0; i < n; i++) {
            int to = end(angles, '/', from);
            d[i] = direction(Integer.parseInt(angles.substring(from, to)));
            from = to + 1;
        }
        if (x.direction == UNKNOWN && n == 1) {
            x.direction = d[0];
        }
        StringBuffer o = new StringBuffer();
        for (int i = 0; i < n; i++) {
            if (d[i] != UNKNOWN && d[i] != x.direction && o.toString().indexOf((char) d[i]) < 0) {
                o.append((char) d[i]);
            }
        }
        x.sides = o.toString();
        x.advice = x.direction != UNKNOWN && status >= 1 && status <= 2 ? status : 0;   // several arrows, none marked: no advice
        return x;
    }

    static int direction(int angle) {
        return angle < -180 || angle > 180 ? UNKNOWN : ManeuverMap.sixteenth(angle);
    }

    private static int count(String s, char c) {
        if (s.length() == 0) {
            return 0;
        }
        int n = 1;
        for (int i = 0; i < s.length(); i++) {
            if (s.charAt(i) == c) {
                n++;
            }
        }
        return n;
    }

    private static int end(String s, char c, int from) {
        int e = s.indexOf(c, from);
        return e < 0 ? s.length() : e;
    }
}
