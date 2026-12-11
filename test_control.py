import json
from pathlib import Path
from unittest.mock import patch
import unittest
import control


class TestCurves(unittest.TestCase):
    def setUp(self):
        self.cfg = control.validate(json.loads(Path(__file__).with_name('curves.json').read_text()))

    def test_channels(self):
        cpu, gpu = (self.cfg[k] for k in control.CHANNELS)
        self.assertEqual(control.target(cpu, 60, 0), 0)
        self.assertEqual(control.target(gpu, 56, 0), 135)
        self.assertEqual(control.target(cpu, 66, 0), 140)
        self.assertEqual(control.target(cpu, 58, 190), 190)
        self.assertEqual(control.target(cpu, 55, 190), 0)
        self.assertEqual(control.target(gpu, 50, 190), 0)
        self.assertEqual(control.target(gpu, 83, 0), 255)
        gpu['enabled'] = False
        self.assertEqual(control.target(gpu, 81, 180), 0)

    def test_invalid(self):
        self.cfg['cpu']['points'][1][1] = 10
        with self.assertRaises(ValueError):
            control.validate(self.cfg)

    def test_loss_of_sensor(self):
        with patch.object(control, 'CONFIG', Path(__file__).with_name('curves.json')), \
             patch.object(control, 'sensors', return_value=[]), \
             patch.object(control, 'read', side_effect=OSError), \
             patch.object(control, 'send') as send:
            with self.assertRaises(OSError):
                control.run()
            send.assert_not_called()


if __name__ == '__main__':
    unittest.main()
