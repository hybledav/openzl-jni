import unittest
from pathlib import Path
from unittest.mock import patch

from scripts.check_jni_exports import exported_symbols


class WindowsExportsTest(unittest.TestCase):
    def test_reads_classic_and_adjusted_ordinal_rows(self):
        symbol = "Java_review_fixture"
        for row in (f"\t[   0] {symbol}", f"\t[   0] +base[   1]  0000 {symbol}"):
            with self.subTest(row=row):
                output = f"[Ordinal/Name Pointer] Table\n{row}\n\t[   1] JNI_OnLoad\n"
                with patch("scripts.check_jni_exports.subprocess.check_output", return_value=output):
                    self.assertEqual(exported_symbols(Path("openzl_jni.dll")), {symbol})


if __name__ == "__main__":
    unittest.main()
