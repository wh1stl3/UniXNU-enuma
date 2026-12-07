import importlib.util
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_mach_msg", DEVICE / "profiles/enuma/mach-msg-object.py")
mach_msg = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(mach_msg)


class MachMsgObjectTests(unittest.TestCase):
    SOURCE = ("static mach_msg_return_t\nmach_msg_trap_send(int value)\n{\n"
              "\treturn value;\n}\n"
              "static mach_msg_return_t\nmach_msg_trap_receive(int value)\n{\n"
              "\treturn value;\n}\n")

    def test_counter_calls_follow_the_two_entry_braces(self):
        result = mach_msg.stage(self.SOURCE)
        self.assertEqual(result.count("extern void enuma_ipc_record(unsigned int);"), 1)
        self.assertIn("mach_msg_trap_send(int value)\n{\n\tenuma_ipc_record(0);\n", result)
        self.assertIn("mach_msg_trap_receive(int value)\n{\n\tenuma_ipc_record(1);\n", result)

    def test_missing_and_duplicate_anchors_are_rejected(self):
        for text in ("", self.SOURCE + self.SOURCE):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "source anchor differs"):
                mach_msg.stage(text)


if __name__ == "__main__":
    unittest.main()
