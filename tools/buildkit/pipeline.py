from dataclasses import dataclass
from pathlib import Path

from .adapter import InputMissing, registered
from .manifest import relative_path
from .node import NodeResult
from .steps import bootimg, definition, firmware, payload, prepare


STEPS = (("prepare", prepare), ("definition", definition), ("payload", payload),
         ("bootimg", bootimg), ("firmware", firmware))


@dataclass
class Context:
    workdir: Path
    outdir: Path
    tools: dict
    outputs: dict
    adt: str
    inputs: object


class Pipeline:
    def __init__(self, *, workdir, tools, outputs, adt, toolchain,
                 inputs=None, manifest_inputs=None, macros=None, patches=None):
        self.workdir = Path(workdir)
        self.tools = tools
        self.outputs = outputs
        self.adt = relative_path(adt)
        self.toolchain = toolchain
        self.inputs = inputs
        self.manifest_inputs = manifest_inputs or []
        self.macros = macros or []
        self.patches = patches or []

    def validate(self, options):
        for name, _ in STEPS:
            registered(self, name)
        if not self.workdir.is_dir():
            raise InputMissing("workdir does not exist")
        return self.inputs

    def key(self, inputs, options):
        return None

    def node(self, inputs, options, workdir):
        ctx = Context(self.workdir, workdir, self.tools, self.outputs, self.adt, inputs)
        outputs = []
        for name, step in STEPS:
            result = step.run(ctx)
            paths = [relative_path(path) for path in result["outputs"]]
            if name == "payload" and self.adt not in paths:
                raise ValueError("payload did not report the ADT output")
            outputs.extend(paths)
        return NodeResult(outputs, self.manifest_inputs, ["adt.random-seed"])
