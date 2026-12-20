#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('source_dt', Path(__file__).with_name('source_dt.py'))
source = importlib.util.module_from_spec(spec)
spec.loader.exec_module(source)


class LocalFixupTest(unittest.TestCase):
    def test_reference_to_node_in_another_fragment(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            overlay_source = root / 'overlay.dts'
            overlay = root / 'overlay.dtbo'
            base_source = root / 'base.dts'
            base = root / 'base.dtb'
            merged = root / 'merged.dtb'
            overlay_source.write_text('''/dts-v1/; /plugin/;
                / { fragment@0 { target-path = "/"; __overlay__ {
                    consumer { dependency = <&panel>; }; }; };
                    fragment@1 { target-path = "/"; __overlay__ {
                    panel: panel { compatible = "test,panel"; }; }; }; };''')
            base_source.write_text('/dts-v1/; / { compatible = "test,base"; };')
            for src, dst in ((overlay_source, overlay), (base_source, base)):
                subprocess.run(['dtc', '-@', '-I', 'dts', '-O', 'dtb', '-o', dst, src], check=True)
            source.resolve_local_overlay_fixups(overlay, 'fdtput')
            subprocess.run(['fdtoverlay', '-i', base, '-o', merged, overlay], check=True)
            nodes = source.fdt(merged.read_bytes())
            self.assertEqual(nodes['/consumer']['dependency'], nodes['/panel']['phandle'])


if __name__ == '__main__':
    unittest.main()
