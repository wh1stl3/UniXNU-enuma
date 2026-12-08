import importlib.util
import json
from pathlib import Path
import unittest


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "enuma_pthread_kernel", DEVICE / "profiles/enuma/pthread-kernel.py")
pthread = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(pthread)


class PthreadKernelTests(unittest.TestCase):
    def test_report_requires_pinned_target_and_isolated_symbols(self):
        valid = {
            "revision": pthread.REVISION, "sources": 3, "target": "arm64-apple-ios17.0",
            "target_audited": True, "registration_observed": False, "missing_kernel_names": [],
            "namespace_collisions_isolated": ["_pthread_kern", "_current_uthread"],
        }
        pthread.validate_report(valid)
        for key, value in (("revision", "wrong"), ("sources", 2), ("target_audited", False),
                           ("registration_observed", True), ("missing_kernel_names", ["_missing"]),
                           ("namespace_collisions_isolated", ["_pthread_kern"])):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "invalid pthread"):
                pthread.validate_report({**valid, key: value})

    def test_profile_declares_the_real_inputs(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        node = profile["nodes"]["pthread-kernel"]
        self.assertEqual([item["node"] for item in node["inputs"] if "node" in item],
                         ["headers", "sdk-headers", "xnu-objects"])
        self.assertEqual(node["outputs"],
                         ["{out}/result/libpthread_kernel.a", "{out}/result/pthread-kernel.json"])
        self.assertNotIn({"node": "pthread-kernel", "kind": "generated"},
                         profile["nodes"]["definition"]["inputs"])


if __name__ == "__main__":
    unittest.main()
