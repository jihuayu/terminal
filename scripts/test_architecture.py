import unittest
from collections import Counter

from check_architecture import ROOT, format_debt, parse_debt, scan


class BoundaryTest(unittest.TestCase):
    def rules(self, src, path='x/terminal/core/example.kova'):
        return [rule for _, rule, _ in scan(path, src)]

    def test_comments_and_literals(self):
        self.assertEqual(self.rules('/* import x.ui.{A} */ // NSWindow\nlet s = "import x.ui.{B}"'), [])

    def test_multiline_alias(self):
        self.assertEqual(self.rules('import x.\n ui.{\n KeyEvent as K,\n}'), ['ui-core'])
        self.assertEqual(self.rules('import foo = x.terminal.workbench.tabs'), ['extension'])
        self.assertEqual(self.rules('import x.pal.sys.{clock}', 'cmd/main.kova'), ['ui-private'])

    def test_wrong_direction(self):
        self.assertEqual(self.rules('import x.terminal.workbench.tabs', 'x/terminal/view/v.kova'), ['extension'])
        self.assertEqual(self.rules('import x.terminal.core', 'x/ui/widgets.kova'), ['ui-reverse'])

    def test_native(self):
        self.assertEqual(self.rules('extern "c" fn CreateWindowExW()'), ['native-host'])
        self.assertEqual(self.rules('pal_sym("user32", "CreateWindowExW")'), ['native-host'])
        self.assertEqual(self.rules('fn kova_gpu_texture_resize()'), ['render'])
        self.assertEqual(self.rules('', 'cmd/new.m'), ['native-host'])

    def test_build(self):
        self.assertEqual(self.rules('b.path("deps/kova-ui/src/pal/sys_pal.c")', 'build.kova'), ['build'])
        self.assertEqual(self.rules('link("${KOVA_UI_DIR}/x/infra")', 'CMakeLists.txt'), ['build'])

    def test_valid_ports(self):
        self.assertEqual(self.rules('import x.terminal.core.input_encoder.{KEY_HOME}'), [])
        self.assertEqual(self.rules('extern "c" fn CreatePseudoConsole()', 'x/terminal/pal/pty_pal.kova'), [])
        self.assertEqual(self.rules('import x.ui.{KeyEvent}', 'x/terminal/view/v.kova'), [])

    def test_frozen_plugin_header(self):
        path = 'include/terrim/plugin_v1.h'
        src = (ROOT / path).read_text()
        self.assertEqual(self.rules(src, path), [])
        self.assertIn('native-host', self.rules(src + 'void f(void) {}', path))
        self.assertIn('native-host', self.rules(src, 'include/terrim/another.h'))

    def test_ratchet(self):
        edge = ('a.kova', 'render', 'kova_gpu_a')
        previous = Counter({edge: 1})
        self.assertEqual(parse_debt(format_debt(previous)), previous)
        self.assertTrue(Counter({edge: 2}) - previous)
        self.assertFalse(Counter() - previous)
        with self.assertRaises(ValueError):
            parse_debt(format_debt(previous) * 2)


if __name__ == '__main__':
    unittest.main()
