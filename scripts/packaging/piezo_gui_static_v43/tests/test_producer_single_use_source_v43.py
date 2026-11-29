"""Source-only guards; actual PowerShell race regression is a separate fixture."""
from pathlib import Path
import re
import unittest

PREP = Path(__file__).resolve().parents[1]
PRODUCERS = ("source-preflight-v43.ps1", "freeze-v43.ps1", "package-tree-v43.ps1")


def assert_single_use(test, source):
    functions = re.findall(r"(?ms)^function Write-JsonNoOverwrite\([^\n]+\) \{\n(.*?)^\}", source)
    test.assertEqual(len(functions), 1)
    body = functions[0]
    test.assertIn("[IO.FileMode]::CreateNew", body)
    test.assertNotIn("::WriteAllText", source)
    test.assertLess(body.index(".GetBytes("), body.index("[IO.File]::Open("))
    test.assertIn("finally { $stream.Dispose() }", body)
    test.assertRegex(source, r"(?m)^Write-JsonNoOverwrite \$OutputPath \$receipt\s*$")


class ProducerSingleUseSourceTests(unittest.TestCase):
    def test_all_production_writers_create_exclusively(self):
        for name in PRODUCERS:
            with self.subTest(producer=name):
                assert_single_use(self, (PREP / name).read_text(encoding="utf-8"))

    def test_guard_rejects_overwriting_mutation(self):
        for name in PRODUCERS:
            with self.subTest(producer=name):
                source = (PREP / name).read_text(encoding="utf-8")
                with self.assertRaises(AssertionError):
                    assert_single_use(self, source.replace("[IO.FileMode]::CreateNew", "[IO.FileMode]::Create"))

    def test_guard_rejects_detached_safe_writer(self):
        for name in PRODUCERS:
            with self.subTest(producer=name):
                source = (PREP / name).read_text(encoding="utf-8")
                with self.assertRaises(AssertionError):
                    assert_single_use(self, source.replace("Write-JsonNoOverwrite $OutputPath $receipt", "Unsafe-Write $OutputPath $receipt"))


if __name__ == "__main__":
    unittest.main()
