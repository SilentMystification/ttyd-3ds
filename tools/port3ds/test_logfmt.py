#!/usr/bin/env python3
"""Host test of port3ds/plat/logfmt.c (deferred log formatting): builds the file with the host cc and a small driver,
checks that capture then render gives the same text as snprintf for the formats the game logs."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

PLAT = Path(__file__).resolve().parents[2] / "port3ds" / "plat"

DRIVER = r'''
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "logfmt.h"

/* Prints "<capture result>|<deferred text>|<direct text>" for one call. */
static void check(const char* fmt, ...) {
    unsigned char args[240];
    char direct[256], deferred[256];
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int hf;
    int n = logfmt_capture(fmt, ap, args, sizeof(args), &hf);
    vsnprintf(direct, sizeof(direct), fmt, ap2);
    va_end(ap);
    va_end(ap2);
    deferred[0] = '\0';
    if (n >= 0) {
        logfmt_render(fmt, args, n, deferred, sizeof(deferred));
    }
    printf("%d\x01%s\x01%s\n", n >= 0, deferred, direct);
}

#define S(...) check(__VA_ARGS__)

int main(void) {
    S("plain text");
    S("map %s frame %d", "gor_01", 1234);
    S("%5d|%-5d|%05d|%x|%X|%#x|%u", 42, 42, 42, 255, 255, 255, 4000000000u);
    S("%ld %lu %zu", -5L, 7UL, (size_t)99);
    S("%lld %llu %llx", -5000000000LL, 5000000000ULL, 0x123456789abcULL);
    S("%.3f %8.2f %g %e", 3.14159, 2.5, 0.0001, 12345.678);
    S("%c%c %%", 'o', 'k');
    S("%s|%10s|%-10s|%.2s", "abc", "abc", "abc", "abcdef");
    S("%s", (const char*)0);
    S("%p", (void*)0x1234);
    S("%hhu %hd", 300, 70000);
    S("a %d b %s c %f d %lld", 1, "two", 3.0, 4LL);
    S("%*d", 5, 3);   /* not deferred: '*' */
    { int nn; S("%n", &nn); } /* not deferred */
    return 0;
}
'''


class LogFmt(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which("cc") or shutil.which("gcc")
        if cc is None:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        d = Path(cls.tmp.name)
        (d / "driver.c").write_text(DRIVER)
        exe = d / "driver"
        r = subprocess.run([cc, "-O1", "-Wall", "-Wno-format", "-I", str(PLAT), "-o", str(exe), str(d / "driver.c"),
                            str(PLAT / "logfmt.c")], capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(r.stderr)
        cls.rows = [ln.split("\x01", 2) for ln in subprocess.run([str(exe)], capture_output=True, text=True,
                                                               check=True).stdout.splitlines()]

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_deferred_equals_direct(self):
        self.assertEqual(len(self.rows), 14)
        for ok, deferred, direct in self.rows:
            if ok == "1":
                self.assertEqual(deferred, direct)

    def test_unsupported_formats_are_not_deferred(self):
        self.assertEqual([r[0] for r in self.rows[-2:]], ["0", "0"])
        self.assertTrue(all(r[0] == "1" for r in self.rows[:-2]))


if __name__ == "__main__":
    unittest.main()
