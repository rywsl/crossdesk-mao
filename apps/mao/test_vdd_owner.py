import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


class VddOwnerExportTest(unittest.TestCase):
    def test_dll_exports_keep_c_abi_and_add_owner_entrypoint(self):
        definition = (ROOT / "apps/mao/mao_crossdesk.def").read_text(encoding="utf8")
        exports = {
            line.strip()
            for line in definition.splitlines()
            if line.strip() and not line.startswith("LIBRARY") and line != "EXPORTS"
        }
        self.assertTrue(
            {
                "mao_crossdesk_create",
                "mao_crossdesk_request",
                "mao_crossdesk_free_response",
                "mao_crossdesk_destroy",
                "CrossDeskVddOwner",
            }.issubset(exports)
        )

    def test_owner_protocol_is_internal_to_the_dll(self):
        broker = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_broker.cpp").read_text(
            encoding="utf8"
        )
        owner_protocol = (
            ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_owner.cpp"
        ).read_text(encoding="utf8")
        entrypoint = (ROOT / "apps/mao/mao_crossdesk.cpp").read_text(encoding="utf8")
        self.assertIn("SystemRundll32Path", broker)
        self.assertIn("CrossDeskVddOwner", owner_protocol)
        self.assertIn("ParseVddOwnerCommand", entrypoint)
        self.assertIn("RunVddBroker(nullptr, privacy, owner)", entrypoint)
        self.assertIn("if (expected_pid)", broker)
        self.assertIn("ProcessLoadsModule(pid, owner_module)", broker)
        self.assertIn('RunsSiblingExecutable(process.value, L"CrossDesk.exe")', broker)
        self.assertNotIn("crossdesk_session_helper.exe", broker)

    def test_mao_release_does_not_publish_session_helper(self):
        for relative in (
            "apps/mao/stage_release.py",
            "apps/mao/release_verify.py",
            ".github/workflows/mao-library.yml",
        ):
            content = (ROOT / relative).read_text(encoding="utf8")
            self.assertNotIn("crossdesk_session_helper.exe", content, relative)


if __name__ == "__main__":
    unittest.main()
