import importlib.util
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib
import unittest
from unittest import mock


DEVICE = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("definition", DEVICE / "scripts/build-enuma-definition.py")
definition = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(definition)


class DefinitionTests(unittest.TestCase):
    def test_build_rejects_output_outside_device_out(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp) / "device"
            with mock.patch.object(definition, "DEVICE", device), \
                    mock.patch.object(definition, "prepare_output") as prepare:
                with self.assertRaisesRegex(ValueError, "must remain under the device out"):
                    definition.build(Path(tmp) / "elsewhere", device / "board.toml")
            prepare.assert_not_called()

    def test_profile_selects_declared_config(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        node = profile["nodes"]["definition"]
        selected = node["command"][node["command"].index("--config") + 1]
        self.assertEqual(selected, "configs/enuma_ufs_boot.toml")
        self.assertIn({"path": selected, "kind": "source"}, node["inputs"])
        self.assertIn({"path": "configs/enuma_ufs_boot_defconfig", "kind": "source"},
                      node["inputs"])

    def test_device_script_inputs_are_explicit_and_staged(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        inputs = profile["nodes"]["definition"]["inputs"]
        paths = {item["path"] for item in inputs if "path" in item}
        self.assertNotIn("scripts", paths)
        self.assertNotIn("configs", paths)
        self.assertEqual({path for path in paths if path.startswith("scripts/")},
                         {"scripts/build-enuma-definition.py",
                          *("scripts/" + path for path in definition.SCRIPT_INPUTS)})
        self.assertFalse(any(path.startswith("scripts/tests/") for path in paths))

    def test_board_archive_inventory_is_separate_from_live_candidate(self):
        archive_path = "inputs/enuma-legacy/inventory-board-archive.json"
        script_path = "scripts/replace-sheng-ufs-r64.sh"
        archive = json.loads((DEVICE / archive_path).read_text())
        item, = archive["inputs"]
        self.assertEqual(item["path"], script_path)
        self.assertEqual(item["consumer"], ["board.toml archive recipe"])
        self.assertEqual(item["source"],
                         "historical enuma recipe: scripts/replace-sheng-ufs-r64.sh")
        self.assertEqual(item["revision"], "7241641")
        self.assertEqual(item["sha256"],
                         "3b9a392ccf97e9171754706799fcaacc672a4fa3951845fedb1c3b4c8baa8222")
        self.assertEqual(item["bytes"], 295)
        self.assertEqual(item["status"], "historical version")
        full = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        full_inputs = full["nodes"]["definition"]["inputs"]
        self.assertIn({"path": archive_path, "kind": "source"}, full_inputs)
        self.assertIn({"path": script_path, "kind": "source"}, full_inputs)
        live = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        live_paths = {entry.get("inventory", entry.get("path")) for entry in live["inputs"]}
        self.assertNotIn(archive_path, live_paths)
        self.assertNotIn(script_path, live_paths)
        inventory = json.loads((DEVICE / "inputs/enuma-legacy/inventory.json").read_text())
        self.assertNotIn(script_path, {entry["path"] for entry in inventory["inputs"]})

    def test_baseline_script_calls_are_declared(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        paths = {item["path"] for item in profile["nodes"]["definition"]["inputs"]
                 if "path" in item}
        baseline = (definition.BASE / "scripts/build-xnu-4k-baseline.sh").read_text()
        calls = re.findall(r"^\s*(?:python3|bash)\s+(scripts/[A-Za-z0-9_./-]+)", baseline, re.M)
        self.assertTrue(calls)
        for path in calls:
            with self.subTest(path=path):
                if path == "scripts/build-boot-progress.py":
                    sys.path.insert(0, str(definition.BASE / "scripts"))
                    from unixnu.config import parse_config
                    config = parse_config((DEVICE / "configs/enuma_ufs_boot_defconfig").read_text())
                    self.assertIs(config["XNU_BOOT_PROGRESS"], False)
                else:
                    self.assertIn("../../UniXNU/" + path, paths)

    def test_script_test_changes_do_not_invalidate_cache(self):
        with mock.patch.object(sys, "path", [str(DEVICE.parent.parent / "buildkit"), *sys.path]):
            from bk.pipeline import build_nodes
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "scripts/tests").mkdir(parents=True)
            source = root / "scripts/source.py"
            test = root / "scripts/tests/test_source.py"
            source.write_text("source")
            test.write_text("test")
            node = {
                "command": [sys.executable, "-c",
                            "from pathlib import Path; import sys; "
                            "(Path(sys.argv[1]) / 'result').write_text('built')", "{out}"],
                "inputs": [{"path": "scripts/source.py", "kind": "source"}],
                "outputs": ["{out}/result"],
            }
            args = (root / "profile.json", {"root": ".", "nodes": {"definition": node}},
                    root / "work", root / "cache")
            _, executed, first = build_nodes(*args, to="definition", cache_enabled=True)
            self.assertEqual(executed, ["definition"])
            test.write_text("changed test")
            _, executed, second = build_nodes(*args, to="definition", cache_enabled=True)
            self.assertEqual(executed, [])
            self.assertEqual(first, second)
            source.write_text("changed source")
            _, executed, third = build_nodes(*args, to="definition", cache_enabled=True)
            self.assertEqual(executed, ["definition"])
            self.assertNotEqual(first, third)

    def test_staged_scripts_copy_with_official_tree_assembler(self):
        with mock.patch.object(sys, "path", [str(definition.BASE / "scripts"), *sys.path]):
            from unixnu.tree import _copy_scripts
        with tempfile.TemporaryDirectory() as tmp:
            source, target = Path(tmp) / "source", Path(tmp) / "target"
            for name in definition.SCRIPT_INPUTS:
                link = source / name
                link.parent.mkdir(parents=True, exist_ok=True)
                link.symlink_to(DEVICE / "scripts" / name)
            _copy_scripts(source, target)
            copied = {path.relative_to(target).as_posix() for path in target.rglob("*")
                      if path.is_file()}
            self.assertEqual(copied, set(definition.SCRIPT_INPUTS))
            for name in definition.SCRIPT_INPUTS:
                self.assertEqual((target / name).read_bytes(), (DEVICE / "scripts" / name).read_bytes())

    def test_build_rejects_evidence_only_config(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp) / "device"
            out = device / "out" / "node"
            out.mkdir(parents=True)
            config = device / "evidence.toml"
            config.write_text("buildable = false\n")
            with mock.patch.object(definition, "DEVICE", device), \
                    mock.patch.object(definition, "check_repositories") as check:
                with self.assertRaisesRegex(ValueError, "expected a UniXNU format-2 board"):
                    definition.build(out, config)
            check.assert_not_called()

    def test_build_rejects_unbound_boot_progress(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp) / "device"
            out = device / "out" / "node"
            out.mkdir(parents=True)
            (device / "configs").mkdir()
            (device / "configs/test_defconfig").write_text("CONFIG_XNU_BOOT_PROGRESS=y\n")
            config = device / "board.toml"
            config.write_text('schema_version = 2\n[board]\nos_profile = "ipados-17.7.11-21H461"\n'
                              '[kernel]\ndefconfig = "test_defconfig"\n')
            with mock.patch.object(definition, "DEVICE", device), \
                    mock.patch.object(definition, "check_repositories") as check:
                with self.assertRaisesRegex(ValueError, "requires XNU_BOOT_PROGRESS=n"):
                    definition.build(out, config)
            check.assert_not_called()

    def test_build_forwards_observation_config(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp) / "device"
            out = device / "out" / "node"
            out.mkdir(parents=True)
            config = DEVICE / "configs/enuma_observation.toml"
            (device / "configs").mkdir()
            (device / "configs/enuma_defconfig").write_text("CONFIG_XNU_BOOT_PROGRESS=n\n")
            prepared = (out / "device", out / "unixnu-output", {"donor": "/donor"})
            with mock.patch.object(definition, "DEVICE", device), \
                    mock.patch.object(definition, "check_repositories"), \
                    mock.patch.object(definition, "prepare_output", return_value=prepared) as prepare, \
                    mock.patch.object(definition, "python_wrapper", return_value=out / "bin"), \
                    mock.patch.object(definition, "run", return_value={}) as run, \
                    mock.patch.object(definition.shutil, "copyfile"):
                definition.build(out, config)
            prepare.assert_called_once_with(out, config, "enuma_defconfig")
            self.assertEqual(run.call_args_list[0].args[1][2], "enuma_defconfig")

    def test_build_uses_selected_board_defconfig(self):
        with tempfile.TemporaryDirectory() as tmp:
            device = Path(tmp) / "device"
            out = device / "out" / "node"
            out.mkdir(parents=True)
            config = device / "chosen.toml"
            config.write_text('schema_version = 2\n[board]\nos_profile = "ipados-17.7.11-21H461"\n'
                              '[kernel]\ndefconfig = "chosen_defconfig"\n')
            (device / "configs").mkdir()
            (device / "configs/chosen_defconfig").write_text("CONFIG_XNU_BOOT_PROGRESS=n\n")
            prepared = (out / "device", out / "unixnu-output", {"donor": "/donor"})
            with mock.patch.object(definition, "DEVICE", device), \
                    mock.patch.object(definition, "check_repositories"), \
                    mock.patch.object(definition, "prepare_output", return_value=prepared) as prepare, \
                    mock.patch.object(definition, "python_wrapper", return_value=out / "bin"), \
                    mock.patch.object(definition, "run", return_value={}) as run, \
                    mock.patch.object(definition.shutil, "copyfile"):
                definition.build(out, config)
            prepare.assert_called_once_with(out, config, "chosen_defconfig")
            self.assertEqual(run.call_args_list[0].args[1][2], "chosen_defconfig")
            self.assertEqual(run.call_args_list[1].args[1][0:3], ["./unixnu", "build", "kernel"])
            self.assertEqual(definition.work_path("chosen_defconfig"), definition.WORK.parent / "chosen")

    def test_ufs_board_and_policy_inputs(self):
        sys.path.insert(0, str(definition.BASE / "scripts"))
        from unixnu.config import parse_config
        board = tomllib.loads((DEVICE / "configs/enuma_ufs_boot.toml").read_text())
        config = parse_config((DEVICE / "configs/enuma_ufs_boot_defconfig").read_text())
        self.assertEqual(board["schema_version"], 2)
        self.assertEqual(board["adt"]["defaults"]["u32"]["vmm-present"], 1)
        self.assertEqual(board["kernel"]["store_provider"], "r64")
        self.assertEqual(board["kernel"]["defconfig"], "enuma_ufs_boot_defconfig")
        for key in ("XNU_NATIVE_UFS", "XNU_NATIVE_VIRTIO_BLOCK", "XNU_NATIVE_RAM_BLOCK",
                    "XNU_SOURCE_CORECRYPTO14", "XNU_VERIFIED_ROOT_PROBE", "XNU_OWNER_ROOT_AUDIT",
                    "XNU_OWNER_ROOT_TRUST", "XNU_OWNER_CACHE_MOUNT", "XNU_OWNER_CACHE_STARTUP",
                    "XNU_OWNER_BOOT_MANIFEST", "XNU_OWNER_DATA_MOUNT", "XNU_OWNER_UNION_SYSTEMOS"):
            self.assertIs(config[key], True, key)
        self.assertEqual(config["XNU_CRYPTO_BOOTSTRAP"], "prelinked")
        args = board["payload"]["kernel_args"]
        self.assertIn("native-ufs-root=1", args)
        self.assertIn("offline-owner-root-check=1", args)
        self.assertFalse(any(arg == "rd=md0" or arg.startswith("rd=md0-") for arg in args))
        archives = board["kernel"]["archives"]
        self.assertTrue(any(entry.endswith("build-enuma-verified-block-dispatch.py") for entry in archives))
        self.assertTrue(any(entry.endswith("build-enuma-verified-root-archive.py --with-probe") for entry in archives))
        self.assertFalse(any("--mode observation" in entry for entry in archives))
        env = definition.owner_environment(board)
        self.assertEqual(env["ENUMA_VERIFIED_ROOT_OS_SAMPLES"], str(definition.OWNER_SAMPLES))
        board["payload"]["adt"]["root_match_volume_uuid"] = "00000000-0000-0000-0000-000000000000"
        with self.assertRaisesRegex(ValueError, "policy UUIDs do not match"):
            definition.owner_environment(board)

    def test_profile_graph_and_definition_outputs(self):
        profile_path = DEVICE / "profiles/enuma-full/profile.json"
        with mock.patch.object(sys, "path", [str(DEVICE.parent.parent / "buildkit"), *sys.path]):
            from bk.nodes import load_profile
            _, profile = load_profile(profile_path)
        nodes = profile["nodes"]
        self.assertTrue({"definition", "payload", "bootimg"}.issubset(nodes))
        for name, parent in (("payload", "definition"), ("bootimg", "payload")):
            self.assertIn({"node": parent, "kind": "generated"}, nodes[name]["inputs"])
            self.assertIn("{node:" + parent + "}", nodes[name]["command"])
        root = (profile_path.parent / profile["root"]).resolve()
        apple_inputs = DEVICE / "out/enuma-declared-apple-inputs-20261208"
        reference = apple_inputs / "reference-22r.macho"
        external_inputs = {apple_inputs / name for name in (
            "kernelcache.decompressed", "original-static-system.bundle", "data.dbr",
            "os-probe-samples.bin",
        )}
        seen_reference = False
        for name, node in nodes.items():
            for item in node["inputs"]:
                with self.subTest(node=name, input=item):
                    self.assertNotEqual(item.get("kind"), "legacy")
                    if "node" in item:
                        self.assertIn(item["node"], nodes)
                        continue
                    path = (root / item["path"]).resolve(strict=True)
                    if any(part == "out" and i + 1 < len(path.parts)
                           and path.parts[i + 1] != "current" for i, part in enumerate(path.parts)):
                        if path == reference:
                            self.assertNotIn("origin", item)
                            seen_reference = True
                        else:
                            self.assertIn(path, external_inputs)
                            self.assertEqual(item["origin"], "external-input")
                            self.assertEqual(set(item["provenance"]),
                                             {"source", "generation", "irreproducible"})
        self.assertTrue(seen_reference)
        self.assertEqual(nodes["definition"]["outputs"], [
            "{out}/mach.development.bcm2837.unstripped.noctf",
            "{out}/kernel/kernel.macho",
        ])

    def test_pmgr_manifest_uses_private_tree(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            device, feeds, corecrypto, out = (root / "device", root / "feeds",
                                             root / "corecrypto", root / "out")
            device.mkdir()
            feeds.mkdir()
            corecrypto.mkdir()
            out.mkdir()
            (feeds / "marker").write_text("source")
            (corecrypto / "marker").write_text("restricted source")
            template = root / "pmgr.json"
            template.write_text(json.dumps({"donor": "/donor", "donor_sha256": "hash"}))
            headers = root / "headers"
            headers.mkdir()
            for name, _ in definition.HEADER_MANIFESTS:
                (headers / name).write_text("[]")
            with mock.patch.object(definition, "DEVICE", device), \
                    mock.patch.object(definition, "FEEDS", feeds), \
                    mock.patch.object(definition, "CORECRYPTO", corecrypto), \
                    mock.patch.object(definition, "TEMPLATE", template), \
                    mock.patch.object(definition, "HEADER_SOURCE", headers), \
                    mock.patch.object(definition, "stage_source") as stage_source:
                selected = device / "configs" / "chosen-by-profile.toml"
                overlay, output, inputs = definition.prepare_output(out, selected, "enuma_defconfig")
            tree = output / definition.WORK / "tree"
            self.assertEqual(stage_source.call_args_list, [
                mock.call(tree, definition.LLVM_SOURCE, definition.LLVM_COMMIT, "llvm-project"),
                mock.call(tree, definition.LIBC_SOURCE, definition.LIBC_COMMIT, "Libc"),
            ])
            manifest = json.loads((tree / "build/sheng-platform-power/inputs.json").read_text())
            self.assertEqual(manifest, inputs)
            self.assertEqual(manifest["tree"], str(tree))
            self.assertEqual(manifest["donor"], "/donor")
            self.assertEqual((overlay / "board.toml").readlink(), selected)
            scripts = overlay / "scripts"
            staged = {path.relative_to(scripts).as_posix() for path in scripts.rglob("*")
                      if path.is_symlink()}
            self.assertEqual(staged, set(definition.SCRIPT_INPUTS))
            for name in definition.SCRIPT_INPUTS:
                self.assertEqual((scripts / name).readlink(), device / "scripts" / name)
            self.assertEqual((output / "feeds/marker").read_text(), "source")
            self.assertEqual((output / "feeds/corecrypto-2023-c0651bae/marker").read_text(),
                             "restricted source")
            for name, _ in definition.HEADER_MANIFESTS:
                self.assertEqual((tree / ".cache/sources" / name).read_bytes(),
                                 (headers / name).read_bytes())

    def test_environment_discards_inherited_linker_flags(self):
        inherited = {"LDFLAGS_KERNEL_ONLY": "bad", "UNIFDEF": "bad",
                     "GIT_CONFIG_GLOBAL": "/private/git.config", "GIT_CONFIG_NOSYSTEM": "1",
                     "ZERO_AR_DATE": "1"}
        with mock.patch.dict("os.environ", inherited, clear=True):
            env = definition.environment()
        self.assertNotIn("LDFLAGS_KERNEL_ONLY", env)
        self.assertNotIn("UNIFDEF", env)
        self.assertEqual(env["GIT_CONFIG_GLOBAL"], "/private/git.config")
        self.assertEqual(env["GIT_CONFIG_NOSYSTEM"], "1")
        self.assertEqual(env["ZERO_AR_DATE"], "1")
        self.assertNotIn("GIT_CONFIG_COUNT", env)

    def test_xnu_extra_cflags_keep_warnings_and_stabilize_paths(self):
        flags = definition.xnu_extra_cflags(Path("/private/tree"))
        self.assertIn("-Wno-missing-designated-field-initializers", flags)
        self.assertIn("-ffile-prefix-map=/private/tree=/__enuma_build__", flags)
        self.assertIn("-fdebug-compilation-dir=/__enuma_build__", flags)

    def test_header_inputs_cover_all_manifest_blobs(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        inputs = profile["nodes"]["definition"]["inputs"]
        prefix = "inputs/enuma-core-ext/.cache/sources/"
        declared = {item["path"][len(prefix):]: item for item in inputs
                    if item.get("path", "").startswith(prefix)}
        expected = set()
        for name, _ in definition.HEADER_MANIFESTS:
            expected.add(name)
            for entry in json.loads((definition.HEADER_SOURCE / name).read_text()):
                if entry["type"] == "file" and entry["name"].endswith(".h"):
                    expected.add("verified-git-blobs/" + entry["sha"])
        self.assertEqual(len(expected), 29)
        self.assertEqual(set(declared), expected)
        for name in expected:
            self.assertEqual(declared[name]["kind"], "external")
            self.assertEqual(declared[name]["sha256"],
                             hashlib.sha256((definition.HEADER_SOURCE / name).read_bytes()).hexdigest())

    def test_offline_header_staging_and_both_wrapper_forms(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            tree = out / "tree"
            cache = tree / ".cache/sources"
            cache.mkdir(parents=True)
            (tree / ".cache/xnu-work/iokit/DriverKit").mkdir(parents=True)
            (tree / "scripts").mkdir()
            script = tree / "scripts/prepare-xnu-source.py"
            shutil.copyfile(definition.BASE / "scripts/prepare-xnu-source.py", script)
            for name, _ in definition.HEADER_MANIFESTS:
                shutil.copyfile(definition.HEADER_SOURCE / name, cache / name)
            wrapper = definition.python_wrapper(out, tree) / "python3"
            for command in (str(script), "scripts/prepare-xnu-source.py"):
                result = subprocess.run([str(wrapper), command], cwd=tree, text=True,
                                        capture_output=True, check=True)
                self.assertIn("Restored 0 omitted public headers", result.stdout)
            previous = os.getcwd()
            try:
                os.chdir(tree)
                with mock.patch("urllib.request.urlopen", side_effect=AssertionError("unexpected fetch")):
                    runpy.run_path(str(script), run_name="__main__")
            finally:
                os.chdir(previous)
            for manifest, directory in definition.HEADER_MANIFESTS:
                for entry in json.loads((cache / manifest).read_text()):
                    if entry["type"] == "file" and entry["name"].endswith(".h"):
                        target = tree / ".cache/xnu-work" / directory / entry["name"]
                        blob = definition.HEADER_SOURCE / "verified-git-blobs" / entry["sha"]
                        self.assertEqual(target.read_bytes(), blob.read_bytes())

    def test_missing_or_corrupt_blob_stops_before_fetch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "tree/.cache/sources"
            cache.mkdir(parents=True)
            source = root / "headers"
            (source / "verified-git-blobs").mkdir(parents=True)
            blob = "a" * 40
            for index, (name, _) in enumerate(definition.HEADER_MANIFESTS):
                entries = [{"name": "test.h", "type": "file", "sha": blob}] if index == 0 else []
                (cache / name).write_text(json.dumps(entries))
            with mock.patch.object(definition, "HEADER_SOURCE", source):
                with self.assertRaises(FileNotFoundError):
                    definition.stage_headers(root / "tree")
                (source / "verified-git-blobs" / blob).write_bytes(b"corrupt")
                with self.assertRaisesRegex(ValueError, "Git blob hash mismatch: test.h"):
                    definition.stage_headers(root / "tree")

    def test_source_inputs_are_pinned_by_tree_digest(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        official = runpy.run_path(str(definition.BASE / "scripts/linux/prepare-xnu.py"))
        for source, commit, constant in (
            (definition.LLVM_SOURCE, definition.LLVM_COMMIT, "LLVM_COMMIT"),
            (definition.LIBC_SOURCE, definition.LIBC_COMMIT, "LIBC_COMMIT"),
        ):
            with self.subTest(source=source):
                entries = [item for item in profile["nodes"]["definition"]["inputs"]
                           if item.get("path") == str(source)]
                self.assertEqual(len(entries), 1)
                self.assertEqual(entries[0]["kind"], "external")
                self.assertRegex(entries[0]["sha256"], r"^[0-9a-f]{64}$")
                self.assertEqual(commit, official[constant])

    def test_migrated_inputs_match_definition_and_pmgr(self):
        profile = json.loads((DEVICE / "profiles/enuma-full/profile.json").read_text())
        pmgr = json.loads(definition.TEMPLATE.read_text())
        declared = {item["path"]: item for item in profile["nodes"]["definition"]["inputs"]}
        corecrypto = declared[str(definition.CORECRYPTO)]
        self.assertEqual(corecrypto["kind"], "external")
        self.assertEqual(corecrypto["sha256"],
                         "3971f4c6aea4f5a0a56e348382a82864421f08603281ec2d1a719cdd3153a398")
        samples = declared[str(definition.OWNER_SAMPLES)]
        self.assertEqual(samples["kind"], "external")
        self.assertEqual(samples["sha256"],
                         "854713cdd9059822d0c9541d579677696b39c1f5c99378919ee8b63f3b544b7b")
        self.assertEqual(len(definition.OWNER_SAMPLES.read_bytes()), 16384)
        self.assertEqual(hashlib.sha256(definition.OWNER_SAMPLES.read_bytes()).hexdigest(),
                         samples["sha256"])
        for name in ("donor", "candidate"):
            item = declared[pmgr[name]]
            self.assertEqual(item["kind"], "external")
            self.assertEqual(item["sha256"], pmgr[name + "_sha256"])

    def test_active_apple_inputs_match_consumers_and_declarations(self):
        profile = json.loads((DEVICE / "profiles/enuma/profile.json").read_text())
        donor = "out/enuma-declared-apple-inputs-20261208/kernelcache.decompressed"
        trust = "out/enuma-declared-apple-inputs-20261208/original-static-system.bundle"
        for script, name, path in (("prelink.py", "DONOR", donor),
                                   ("real-bindings.py", "DONOR", donor),
                                   ("package.py", "TRUST", trust)):
            namespace = runpy.run_path(str(DEVICE / "profiles/enuma" / script))
            self.assertEqual(namespace[name], DEVICE / path)
        for node, path, digest in (
            ("bootstrap-prelink", donor, "f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7"),
            ("pmgr-binding", donor, "f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7"),
            ("final-prelink", donor, "f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7"),
            ("payload", trust, "7416ca4f8377146626bb284e2133c76bee6cb4e3ee0af5d648b186235a7323a7"),
        ):
            entries = [item for item in profile["nodes"][node]["inputs"] if item.get("path") == path]
            self.assertEqual(len(entries), 1)
            entry = entries[0]
            self.assertEqual((entry["kind"], entry["origin"], entry["sha256"]),
                             ("external", "external-input", digest))
            self.assertEqual(set(entry["provenance"]), {"source", "generation", "irreproducible"})
            self.assertTrue(all(value.strip() for value in entry["provenance"].values()))
            self.assertEqual(hashlib.sha256((DEVICE / path).read_bytes()).hexdigest(), digest)

    def test_config_contents_invalidate_buildkit_cache(self):
        with mock.patch.object(sys, "path", [str(DEVICE.parent.parent / "buildkit"), *sys.path]):
            from bk.pipeline import build_nodes
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = root / "board.toml"
            config.write_text("first")
            node = {
                "command": [sys.executable, "-c",
                            "from pathlib import Path; import sys; "
                            "(Path(sys.argv[1]) / 'result').write_bytes(Path(sys.argv[2]).read_bytes())",
                            "{out}", "board.toml"],
                "inputs": [{"path": "board.toml", "kind": "source"}],
                "outputs": ["{out}/result"],
            }
            profile = {"root": ".", "nodes": {"definition": node}}
            args = (root / "profile.json", profile, root / "work", root / "cache")
            _, executed, first = build_nodes(*args, to="definition", cache_enabled=True)
            self.assertEqual(executed, ["definition"])
            _, executed, reused = build_nodes(*args, to="definition", cache_enabled=True)
            self.assertEqual(executed, [])
            self.assertEqual(first, reused)
            config.write_text("second")
            outputs, executed, changed = build_nodes(*args, to="definition", cache_enabled=True)
            self.assertEqual(executed, ["definition"])
            self.assertNotEqual(first, changed)
            self.assertEqual(outputs["definition"][0].read_text(), "second")

    def test_source_staging_and_rejections(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            env = definition.environment()
            fetch = runpy.run_path(str(definition.BASE / "scripts/linux/prepare-xnu.py"))["fetch"]
            key_spec = importlib.util.spec_from_file_location(
                "buildkit_key", DEVICE.parent.parent / "buildkit/bk/key.py"
            )
            buildkit_key = importlib.util.module_from_spec(key_spec)
            key_spec.loader.exec_module(buildkit_key)
            for name, relative, url, paths in (
                ("llvm-project", "compiler-rt/lib/profile/InstrProfiling.c",
                 "https://github.com/llvm/llvm-project",
                 ("compiler-rt/lib/profile", "compiler-rt/include/profile")),
                ("Libc", "include/stdio.h",
                 "https://github.com/apple-oss-distributions/Libc.git", ("include",)),
            ):
                with self.subTest(source=name):
                    source = root / name
                    source.mkdir()
                    subprocess.run(["git", "init", "-q", str(source)], env=env, check=True)
                    subprocess.run(["git", "-C", str(source), "config", "user.name", "test"], env=env, check=True)
                    subprocess.run(["git", "-C", str(source), "config", "user.email", "test@example.invalid"], env=env, check=True)
                    content = source / relative
                    content.parent.mkdir(parents=True)
                    content.write_text("source\n")
                    subprocess.run(["git", "-C", str(source), "add", "."], env=env, check=True)
                    subprocess.run(["git", "-C", str(source), "commit", "-qm", "fixture"], env=env, check=True)
                    commit = subprocess.check_output(["git", "-C", str(source), "rev-parse", "HEAD"],
                                                     env=env, text=True).strip()
                    tree = root / "tree"
                    definition.stage_source(tree, source, commit, name)
                    staged = tree / ".cache/linux" / name
                    self.assertEqual((staged / relative).read_text(), "source\n")
                    self.assertEqual(subprocess.check_output(
                        ["git", "-C", str(staged), "rev-parse", "HEAD"], env=env, text=True
                    ).strip(), commit)
                    with mock.patch("subprocess.run", wraps=subprocess.run) as git:
                        fetch(staged, url, commit, *paths)
                    git.assert_called_once_with(
                        ["git", "-C", staged, "rev-parse", "HEAD"], capture_output=True, text=True
                    )
                    digest = buildkit_key.input_digest(source)
                    content.write_text("changed\n")
                    self.assertNotEqual(buildkit_key.input_digest(source), digest)
                    with self.assertRaisesRegex(ValueError, "checkout is not clean"):
                        definition.stage_source(root / "dirty", source, commit, name)
                    with self.assertRaisesRegex(ValueError, "expected"):
                        definition.stage_source(root / "wrong", source, "0" * 40, name)


if __name__ == "__main__":
    unittest.main()
