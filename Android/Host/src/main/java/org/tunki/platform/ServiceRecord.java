package org.tunki.platform;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.UUID;

/** What Android can use of a Bluetooth service record, which is a sequence of
 * SDP data elements: attribute numbers, each followed by its value. */
final class ServiceRecord {
    private static final int UNSIGNED = 1, UUID_TYPE = 3, TEXT = 4, SEQUENCE = 6, ALTERNATIVE = 7;
    private static final int SERVICES = 0x0001, PROTOCOLS = 0x0004, NAME = 0x0100;
    private static final long BASE_LOW = 0x800000805f9b34fbL, BASE_HIGH = 0x0000000000001000L;
    private static final UUID RFCOMM = shortUUID(0x0003);
    private static final int DEEPEST = 16;

    /** The first service class. */
    final UUID service;
    /** The RFCOMM channel, or 0 without one. */
    final int channel;
    /** Empty without one. */
    final String name;
    private ServiceRecord(UUID service, int channel, String name) { this.service = service; this.channel = channel; this.name = name; }

    private static final class Element {
        final int type;
        final byte[] value;
        final List<Element> children;
        Element(int type, byte[] value, List<Element> children) { this.type = type; this.value = value; this.children = children; }
        /** The value of an unsigned number of up to four bytes, or -1. */
        long number() {
            if (type != UNSIGNED || value.length > 4) return -1;
            return bits(value, 0, value.length);
        }
        UUID uuid() {
            if (type != UUID_TYPE) return null;
            if (value.length == 16) return new UUID(bits(value, 0, 8), bits(value, 8, 8));
            return value.length == 2 || value.length == 4 ? shortUUID(bits(value, 0, value.length)) : null;
        }
    }
    private static final class Reader {
        final byte[] bytes;
        int at;
        final int end;
        Reader(byte[] bytes, int at, int end) { this.bytes = bytes; this.at = at; this.end = end; }
        int take(int count) {
            if (count < 0 || count > end - at) throw new IllegalArgumentException("A service record ends early");
            int start = at; at += count; return start;
        }
        Element next(int depth) {
            if (depth > DEEPEST) throw new IllegalArgumentException("A service record is nested too deeply");
            int header = bytes[take(1)] & 0xff, type = header >> 3, size = header & 7, count;
            if (type == 0) count = 0;
            else if (size < 5) count = 1 << size;
            else {
                int width = 1 << (size - 5); long length = bits(bytes, take(width), width);
                if (length > end - at) throw new IllegalArgumentException("A service record ends early");
                count = (int) length;
            }
            int start = take(count); byte[] value = new byte[count]; System.arraycopy(bytes, start, value, 0, count);
            List<Element> children = new ArrayList<>();
            if (type == SEQUENCE || type == ALTERNATIVE) for (Reader inner = new Reader(value, 0, count); inner.at < count;) children.add(inner.next(depth + 1));
            return new Element(type, value, children);
        }
    }
    private static long bits(byte[] bytes, int start, int count) {
        long value = 0; for (int i = start; i < start + count; i++) value = value << 8 | (bytes[i] & 0xff); return value;
    }
    static UUID shortUUID(long number) { return new UUID(number << 32 | BASE_HIGH, BASE_LOW); }
    /** Reads a UUID's text, in its short or full form. */
    static UUID uuid(String text) {
        if (text.length() == 4 || text.length() == 8) return shortUUID(Long.parseLong(text, 16));
        return UUID.fromString(text);
    }

    /** Reads a record. Throws if it is malformed or names no service. */
    static ServiceRecord parse(byte[] bytes) {
        Reader reader = new Reader(bytes, 0, bytes.length); Element record = reader.next(0);
        if (record.type != SEQUENCE || reader.at != bytes.length || record.children.size() % 2 != 0) throw new IllegalArgumentException("Not a service record");
        UUID service = null; int channel = 0; String name = "";
        for (int i = 0; i < record.children.size(); i += 2) {
            long attribute = record.children.get(i).number(); Element value = record.children.get(i + 1);
            if (attribute == SERVICES) { Element first = value.type == SEQUENCE && !value.children.isEmpty() ? value.children.get(0) : value; service = first.uuid(); }
            else if (attribute == PROTOCOLS) channel = channel(value);
            else if (attribute == NAME && value.type == TEXT) name = new String(value.value, StandardCharsets.UTF_8).replace("\0", "");
        }
        if (service == null) throw new IllegalArgumentException("A service record names no service");
        return new ServiceRecord(service, channel, name);
    }
    private static int channel(Element protocols) {
        // A service that is reached in several ways has an alternative of stacks.
        if (protocols.type == ALTERNATIVE) { for (Element stack : protocols.children) { int found = channel(stack); if (found != 0) return found; } return 0; }
        for (Element layer : protocols.children) {
            if (layer.children.size() < 2 || !RFCOMM.equals(layer.children.get(0).uuid())) continue;
            long number = layer.children.get(1).number();
            if (number >= 1 && number <= 30) return (int) number;
        }
        return 0;
    }

    /** A record that says only which service there is. */
    static byte[] of(UUID service) {
        ByteArrayOutputStream uuid = new ByteArrayOutputStream(); long high = service.getMostSignificantBits();
        boolean based = service.getLeastSignificantBits() == BASE_LOW && (high & 0xffffffffL) == BASE_HIGH; long number = high >>> 32;
        if (based && number <= 0xffff) { uuid.write(UUID_TYPE << 3 | 1); write(uuid, number, 2); }
        else if (based) { uuid.write(UUID_TYPE << 3 | 2); write(uuid, number, 4); }
        else { uuid.write(UUID_TYPE << 3 | 4); write(uuid, high, 8); write(uuid, service.getLeastSignificantBits(), 8); }
        byte[] services = sequence(uuid.toByteArray());
        ByteArrayOutputStream record = new ByteArrayOutputStream(); record.write(UNSIGNED << 3 | 1); write(record, SERVICES, 2); record.write(services, 0, services.length);
        return sequence(record.toByteArray());
    }
    private static void write(ByteArrayOutputStream out, long value, int count) { for (int i = count - 1; i >= 0; i--) out.write((int) (value >>> 8 * i)); }
    private static byte[] sequence(byte[] content) {
        // What is written here always fits a length of one byte.
        ByteArrayOutputStream out = new ByteArrayOutputStream(); out.write(SEQUENCE << 3 | 5); out.write(content.length); out.write(content, 0, content.length); return out.toByteArray();
    }
}
