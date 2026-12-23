package org.tunki.platform;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;

/** Tests of PreparedWrites, which needs nothing of Android: these run on the computer that builds. */
final class PreparedWritesTests {
    private static void check(boolean condition, String what) { if (!condition) throw new AssertionError(what); }
    private static byte[] text(String value) { return value.getBytes(java.nio.charset.StandardCharsets.US_ASCII); }
    public static void main(String[] arguments) {
        Map<Long, byte[]> values = new LinkedHashMap<>();
        check(new PreparedWrites().join(values) == 0 && values.isEmpty(), "nothing");

        PreparedWrites writes = new PreparedWrites();
        check(writes.add(2, 0, text("long ")) == 0 && writes.add(1, 0, text("other")) == 0 && writes.add(2, 5, text("value")) == 0, "parts");
        check(writes.join(values) == 0, "joined");
        check(new ArrayList<>(values.keySet()).equals(Arrays.asList(2L, 1L)), "the order of the first parts");
        check(Arrays.equals(values.get(2L), text("long value")) && Arrays.equals(values.get(1L), text("other")), "values");

        values.clear(); writes = new PreparedWrites();
        writes.add(1, 0, text("abcdef")); writes.add(1, 2, text("XY"));
        check(writes.join(values) == 0 && Arrays.equals(values.get(1L), text("abXYef")), "a part written over");

        values.clear(); writes = new PreparedWrites();
        writes.add(1, 0, text("ab")); writes.add(1, 3, text("c"));
        check(writes.join(values) == PreparedWrites.INVALID_OFFSET, "a gap");
        writes = new PreparedWrites(); writes.add(1, 1, text("a"));
        check(writes.join(new LinkedHashMap<>()) == PreparedWrites.INVALID_OFFSET, "no start");

        writes = new PreparedWrites(); writes.add(1, 0, new byte[500]); writes.add(1, 500, new byte[12]);
        values.clear(); check(writes.join(values) == 0 && values.get(1L).length == 512, "the longest value");
        writes.add(1, 512, new byte[1]);
        check(writes.join(new LinkedHashMap<>()) == PreparedWrites.INVALID_LENGTH, "a longer one");

        writes = new PreparedWrites();
        for (int part = 0; part < 128; part++) check(writes.add(1, part, new byte[1]) == 0, "room");
        check(writes.add(1, 128, new byte[1]) == PreparedWrites.QUEUE_FULL, "no room");
        System.out.println("PreparedWrites ok");
    }
}
