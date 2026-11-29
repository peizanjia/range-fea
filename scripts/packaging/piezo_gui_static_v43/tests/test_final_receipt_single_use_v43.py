"""Source guards only: no PowerShell, producer, process or product is executed."""
from pathlib import Path
import re
import unittest

SCRIPTS = (
    'test-static-chain-v43.ps1', 'test-root-seal-boundary-v43.ps1',
    'test-finalize-integrity-candidate-v43.ps1', 'test-preflight-gates-v43.ps1',
    'test-static-gates-v43.ps1', 'test-source-scope-v43.ps1',
    'test-negative-static-chain-v43.ps1',
)
ROOT = Path(__file__).resolve().parent
FUNCTION = re.compile(
    r'(?m)^([ \t]*)function Write-V43FinalReceiptNoOverwrite\('
    r'\[string\]\$Path, \[string\]\$Json\) \{\n(.*?)^\1\}', re.S)


def guarded(source):
    functions = list(FUNCTION.finditer(source))
    if len(functions) != 1:
        return False
    body = functions[0].group(2)
    return (
        '[IO.FileMode]::CreateNew' in body
        and '[IO.FileAccess]::Write' in body
        and 'GetBytes($Json)' in body
        and 'finally { $stream.Dispose() }' in body
        and 'WriteAllText' not in body
        and re.search(r'(?m)^\s*Write-V43FinalReceiptNoOverwrite \$OutputPath ', source) is not None
        and re.search(r'WriteAllText\(\s*\$OutputPath\b', source) is None
    )


class FinalReceiptSingleUse(unittest.TestCase):
    def test_final_outputs_use_exclusive_writer(self):
        for name in SCRIPTS:
            with self.subTest(script=name):
                self.assertTrue(guarded((ROOT/name).read_text(encoding='utf-8-sig')))

    def test_overwrite_mode_mutant_is_rejected(self):
        for name in SCRIPTS:
            with self.subTest(script=name):
                source = (ROOT/name).read_text(encoding='utf-8-sig')
                self.assertFalse(guarded(source.replace('[IO.FileMode]::CreateNew', '[IO.FileMode]::Create')))

    def test_disconnected_safe_helper_is_rejected(self):
        for name in SCRIPTS:
            with self.subTest(script=name):
                source = (ROOT/name).read_text(encoding='utf-8-sig')
                self.assertFalse(guarded(source.replace(
                    'Write-V43FinalReceiptNoOverwrite $OutputPath ', 'Write-UncheckedFinalReceipt $OutputPath ')))


if __name__ == '__main__':
    unittest.main()
