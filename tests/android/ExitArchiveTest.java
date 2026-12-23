// SPDX-License-Identifier: GPL-3.0-or-later
package dev.idroid.panel;

import java.util.HashMap;
import java.util.Map;

public class ExitArchiveTest {
    private static void check(Map<String, Object> record, String expected) {
        String actual = ExitReport.archiveDetail(record, "0.11", "iPadOS");
        if (!expected.equals(actual)) throw new AssertionError(actual);
    }

    public static void main(String[] args) {
        Map<String, Object> record = new HashMap<>();
        check(record, "");
        record.put("latest", "private-id");
        record.put("version", "0.11");
        record.put("system", "iPadOS");
        record.put("time", "2026-12-21T12:34:00Z");
        record.put("seconds", 7L);
        record.put("code", 137);
        String prefix = "\n- Last recorded iPadOS failure (may be from an earlier boot): 2026-12-21T12:34:00Z";
        check(record, prefix + ", status 137 after 7 s");
        if (!ExitReport.archiveDetail(record, "0.10", "iPadOS").isEmpty()
                || !ExitReport.archiveDetail(record, "0.11", "iOS").isEmpty()) throw new AssertionError();
        record.put("code", 0);
        check(record, prefix + ", kernel launch failed");
        for (Object code : new Object[]{72, 82, "137", null}) {
            record.put("code", code);
            check(record, "");
        }
        record.put("code", 137);
        record.put("time", "bad timestamp");
        check(record, "");
        record.clear();
        check(record, "");
        System.out.println("ExitArchive OK");
    }
}
