package org.tunki.platform;

import java.util.Arrays;
import java.util.UUID;

/** Tests of ServiceRecord, which needs nothing of Android: these run on the computer that builds. */
final class ServiceRecordTests {
    private static byte[] bytes(int... values) { byte[] out = new byte[values.length]; for (int i = 0; i < out.length; i++) out[i] = (byte) values[i]; return out; }
    private static void check(boolean condition, String what) { if (!condition) throw new AssertionError(what); }
    private static void refused(String what, int... values) {
        try { ServiceRecord.parse(bytes(values)); } catch (IllegalArgumentException expected) { return; }
        throw new AssertionError(what);
    }
    public static void main(String[] arguments) {
        // Serial Port (0x1101) on RFCOMM channel 5, named "Port".
        byte[] serial = bytes(0x35, 0x22, 0x09, 0, 1, 0x35, 3, 0x19, 0x11, 0x01,
            0x09, 0, 4, 0x35, 0x0c, 0x35, 3, 0x19, 1, 0, 0x35, 5, 0x19, 0, 3, 0x08, 5,
            0x09, 1, 0, 0x25, 4, 'P', 'o', 'r', 't');
        ServiceRecord record = ServiceRecord.parse(serial);
        check(record.service.equals(ServiceRecord.uuid("1101")), "service");
        check(record.channel == 5 && record.name.equals("Port"), "channel and name");

        String[] services = {"1101", "12345678", "a3c87500-8ed3-4bdf-8a39-a01bebede295", "f0000003-0000-1000-8000-00805f9b34fb"};
        for (String text : services) {
            ServiceRecord read = ServiceRecord.parse(ServiceRecord.of(ServiceRecord.uuid(text)));
            check(read.service.equals(ServiceRecord.uuid(text)) && read.channel == 0 && read.name.isEmpty(), text);
        }
        check(ServiceRecord.uuid("1101").equals(UUID.fromString("00001101-0000-1000-8000-00805F9B34FB")), "short form");
        check(Arrays.equals(ServiceRecord.of(ServiceRecord.uuid("1101")), bytes(0x35, 8, 0x09, 0, 1, 0x35, 3, 0x19, 0x11, 0x01)), "encoding");

        for (int length = 0; length < serial.length; length++) {
            int[] part = new int[length]; for (int i = 0; i < length; i++) part[i] = serial[i];
            refused("the first " + length + " bytes", part);
        }
        refused("no service", 0x35, 0);
        refused("an attribute without a value", 0x35, 3, 0x09, 0, 1);
        refused("a length past the end", 0x37, 0xff, 0xff, 0xff, 0xff);
        refused("more after the record", 0x35, 8, 0x09, 0, 1, 0x35, 3, 0x19, 0x11, 0x01, 0);
        int[] nested = new int[200]; for (int i = 0; i < nested.length; i += 2) { nested[i] = 0x35; nested[i + 1] = nested.length - i - 2; }
        refused("deep nesting", nested);
        System.out.println("service record tests ok");
    }
}
