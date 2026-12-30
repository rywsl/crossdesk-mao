import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


class VddOwnerExportTest(unittest.TestCase):
    def test_combined_runtime_embeds_signed_vdd_resources(self):
        resource = (ROOT / "apps/mao/mao_computer_use_runtime_vdd.rc").read_text(encoding="utf8").replace("\\\\", "\\")
        for path in (
            "..\\desktop\\resources\\windows\\vdd\\x64\\MttVDD.inf",
            "..\\desktop\\resources\\windows\\vdd\\x64\\MttVDD.cat",
            "..\\desktop\\resources\\windows\\vdd\\x64\\MttVDD.dll",
            "..\\desktop\\resources\\windows\\vdd\\ARM64\\MttVDD.inf",
            "..\\desktop\\resources\\windows\\vdd\\ARM64\\MttVDD.cat",
            "..\\desktop\\resources\\windows\\vdd\\ARM64\\MttVDD.dll",
        ):
            self.assertIn(path, resource)

    def test_dll_exports_keep_c_abi_and_add_owner_entrypoint(self):
        definition = (ROOT / "apps/mao/mao_computer_use_runtime.def").read_text(encoding="utf8")
        exports = {
            line.strip()
            for line in definition.splitlines()
            if line.strip() and not line.startswith("LIBRARY") and line != "EXPORTS"
        }
        self.assertTrue(
            {
                "mao_computer_use_runtime_create",
                "mao_computer_use_runtime_request",
                "mao_computer_use_runtime_capture_bgrx32",
                "mao_computer_use_runtime_free_response",
                "mao_computer_use_runtime_destroy",
                "MaoComputerUseRuntimeVddOwner",
            }.issubset(exports)
        )

    def test_owner_protocol_is_internal_to_the_dll(self):
        broker = (ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_broker.cpp").read_text(
            encoding="utf8"
        )
        owner_protocol = (
            ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_owner.cpp"
        ).read_text(encoding="utf8")
        entrypoint = (ROOT / "apps/mao/mao_computer_use_runtime.cpp").read_text(encoding="utf8")
        self.assertIn("SystemRundll32Path", broker)
        self.assertIn("MaoComputerUseRuntimeVddOwner", owner_protocol)
        self.assertIn("ParseVddOwnerCommand", entrypoint)
        self.assertIn("RunVddBroker(nullptr, privacy, owner)", entrypoint)
        self.assertIn("if (expected_pid)", broker)
        self.assertIn("ProcessLoadsModule(pid, owner_module)", broker)
        self.assertIn('RunsSiblingExecutable(process.value, L"CrossDesk.exe")', broker)
        self.assertNotIn("crossdesk_session_helper.exe", broker)

    def test_embedded_vdd_resources_are_loaded_from_the_runtime_dll(self):
        driver = (
            ROOT / "apps/desktop/src/platform/windows/virtual_display/vdd_driver.cpp"
        ).read_text(encoding="utf8")
        self.assertIn("GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS", driver)
        self.assertIn("FindResourceW(module", driver)
        self.assertNotIn("FindResourceW(nullptr", driver)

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
