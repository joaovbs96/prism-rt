"""The Houdini dialog scripts against hdPrism's setting descriptors.

The first argument is prism_hydra_scene_bridge_test, whose "contract-dump
setting-descriptors" prints the descriptors. Each committed .ds parameter must
name a setting (Global: its RenderSettings attribute; Viewport: its key, everyday
settings only) with the setting's type, default, choices and range.
"""

import json
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import generate_houdini_settings as gen  # noqa: E402

DESCRIPTORS = []


def parms(path):
    """name -> {field: value text} of a dialog script's parm blocks."""
    found = {}
    for block in re.findall(r"^    parm \{\n(.*?)^    \}", path.read_text(encoding="utf-8"), re.M | re.S):
        fields = {}
        for line in block.splitlines():
            key, _, value = line.strip().partition("\t")
            if key == "parmtag":
                tag = re.match(r'\{ "(\w+)" (".*") \}', value)
                fields[tag.group(1)] = json.loads(tag.group(2))
            else:
                fields[key] = value
        found[json.loads(fields["name"])] = fields
    return found


class HoudiniSettingsTest(unittest.TestCase):
    def test_encoding_matches_houdini(self):
        # Names Houdini gives UsdLux's attributes.
        self.assertEqual(gen.encode_parm("inputs:intensity"), "xn__inputsintensity_i0a")
        self.assertEqual(gen.encode_parm("inputs:color"), "xn__inputscolor_zta")
        self.assertEqual(gen.encode_parm("samples"), "samples")

    def check(self, path, expected):
        found = parms(path)
        self.assertEqual(set(found), {gen.encode_parm(name) for name in expected})
        for name, d in expected.items():
            p = found[gen.encode_parm(name)]
            with self.subTest(setting=d["key"]):
                self.assertEqual(p["type"], gen.TYPES[d["type"]])
                self.assertEqual(p["default"], '{ "%s" }' % gen._default(d))
                self.assertEqual(p["usdvaluetype"], d["type"])
                self.assertEqual(p["spare_category"], d["group"])
                choices = re.findall(r'"([^"]*)" "\1"', p.get("menu", ""))
                self.assertEqual(choices, d["choices"])
                bounds = gen._range(d)
                self.assertEqual(p.get("range"), bounds and "{ %s }" % bounds)
                if "min" in d and "softMin" not in d:
                    self.assertTrue(p["range"].split()[1].endswith("!"))

    def test_global_names_every_attribute(self):
        expected = {gen.ATTRIBUTE.get(d["key"], d["key"]): d for d in DESCRIPTORS if d["key"] not in gen.LOP_OWN}
        self.check(gen.OUT / f"{gen.PLUGIN}_Global.ds", expected)

    def test_viewport_names_everyday_keys(self):
        expected = {d["key"]: d for d in DESCRIPTORS if d["everyday"]}
        self.assertTrue(expected)
        self.check(gen.OUT / f"{gen.PLUGIN}_Viewport.ds", expected)


if __name__ == "__main__":
    DESCRIPTORS.extend(json.loads(gen.dump(sys.argv.pop(1))))
    unittest.main()
