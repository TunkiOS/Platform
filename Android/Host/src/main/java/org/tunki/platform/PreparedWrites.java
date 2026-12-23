package org.tunki.platform;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;

/** The parts of a central's long writes, kept until it says to write them. */
final class PreparedWrites {
    /** The longest value that an attribute has. */
    static final int LONGEST = 512;
    static final int INVALID_OFFSET = 0x07, QUEUE_FULL = 0x09, INVALID_LENGTH = 0x0D;
    private static final int PARTS = 128;
    private static final class Part {
        final long attribute; final int offset; final byte[] bytes;
        Part(long attribute, int offset, byte[] bytes) { this.attribute = attribute; this.offset = offset; this.bytes = bytes; }
    }
    private final List<Part> parts = new ArrayList<>();

    /** Keeps a part, and returns an ATT status. Offsets and lengths are judged when the parts are written. */
    int add(long attribute, int offset, byte[] bytes) {
        if (parts.size() >= PARTS) return QUEUE_FULL;
        parts.add(new Part(attribute, offset, bytes)); return 0;
    }
    /** Joins the parts to one value for each attribute, and returns an ATT status. */
    int join(Map<Long, byte[]> values) {
        for (Part part : parts) {
            byte[] value = values.get(part.attribute); int length = value == null ? 0 : value.length;
            if (part.offset > length) return INVALID_OFFSET;
            int end = part.offset + part.bytes.length;
            if (end > LONGEST) return INVALID_LENGTH;
            value = value == null ? new byte[end] : Arrays.copyOf(value, Math.max(length, end));
            System.arraycopy(part.bytes, 0, value, part.offset, part.bytes.length);
            values.put(part.attribute, value);
        }
        return 0;
    }
}
