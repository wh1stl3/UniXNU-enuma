import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("enuma_ipc", DEVICE / "profiles/enuma/ipc-object.py")
ipc = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ipc)


class IpcObjectTests(unittest.TestCase):
    def test_stage_preserves_lock_and_inserts_receiver_observation(self):
        text = ('static TUNABLE(bool, enforce_strict_reply, "ipc_strict_reply", false);\n'
                '\tipc_voucher_send_preprocessing(kmsg);\n\n'
                '\tport = hdr->msgh_remote_port;\n\tassert(IP_VALID(port));\n'
                '\tip_mq_lock(port);\n')
        result = ipc.stage(text)
        self.assertEqual(result.count('#include "EnumaTxPeer58.inc"'), 1)
        self.assertEqual(result.count("ip_mq_lock(port);"), 1)
        self.assertLess(result.index("proc_selfpid()"), result.index("ip_mq_lock(port);"))
        self.assertLess(result.index("ip_mq_lock(port);"), result.index("enuma_tx_record("))

    def test_stage_rejects_missing_or_duplicate_anchors(self):
        with self.assertRaisesRegex(ValueError, "IPC source anchor differs"):
            ipc.stage("")
        anchor = 'static TUNABLE(bool, enforce_strict_reply, "ipc_strict_reply", false);'
        with self.assertRaisesRegex(ValueError, "IPC source anchor differs"):
            ipc.stage(anchor + anchor)

    def test_compiler_command_keeps_ipc_flags_and_output(self):
        headers, source, output = Path("/private/headers"), Path("/private/ipc_kmsg.c"), Path("/private/ipc_kmsg.o")
        cwd, argv = ipc.command(headers, source, output)
        self.assertEqual(cwd, headers / "build/ios-obj/DEVELOPMENT_ARM64_BCM2837/osfmk/DEVELOPMENT")
        self.assertEqual(argv[argv.index("-xc") + 1], str(source))
        self.assertEqual(argv[argv.index("-o") + 1], str(output))
        self.assertIn("-Wno-shorten-64-to-32", argv)
        self.assertNotIn("-DXNU_NATIVE_LEGACY_DISPLAY=1", argv)
        self.assertIn("NETWORKING", argv)
        self.assertIn("IOKITCPP", argv)


if __name__ == "__main__":
    unittest.main()
