"""Synthetic frames for the local video analysis. No camera files used."""
import argparse
import importlib.util
from pathlib import Path
import unittest

import numpy as np


spec = importlib.util.spec_from_file_location("noise", Path(__file__).with_name("sumire-video-noise.py"))
noise = importlib.util.module_from_spec(spec)
spec.loader.exec_module(noise)


class NoiseTests(unittest.TestCase):
    def setUp(self):
        self.img = np.zeros((60,100,3),dtype=np.uint8)
        self.box = (3,0,97,60)

    def test_clean_and_linear(self):
        self.assertEqual(noise.metrics(self.img,self.box),(0,0))
        self.img[:] = np.arange(100)[None,:,None]
        self.assertEqual(noise.metrics(self.img,self.box),(0,0))

    def test_single_edge(self):
        self.img[:,50:]=255
        detail,edges=noise.metrics(self.img,self.box)
        self.assertLess(detail,2.5)
        self.assertLess(edges,0.065)

    def test_alternating_and_crop(self):
        self.img[30:,::2]=255
        self.assertEqual(noise.metrics(self.img,self.box),(16,0.5))
        self.assertEqual(noise.metrics(self.img,(3,30,97,60)),(32,1))
        self.assertEqual(noise.metrics(self.img,(3,0,97,30)),(0,0))

    def test_bad_input(self):
        for bad in ["0,,40,10", "-1,0,10,10", "0,2,1,2", "1,2,3", "x"]:
            with self.assertRaises(argparse.ArgumentTypeError):
                noise.region(bad)
        for bad in [(2,0,6,10),(3,0,98,10),(3,2,94,61)]:
            with self.assertRaises(ValueError):
                noise.metrics(self.img,bad)
        with self.assertRaises(ValueError):
            noise.metrics(self.img.astype(np.float32),self.box)

    def test_grouping(self):
        rows=[(i,i/30) for i in (2,6,7,10,11,12)]
        self.assertEqual(list(noise.intervals(rows)),[rows[:1],rows[1:3],rows[3:]])
        self.assertEqual(list(noise.intervals([])),[])


if __name__ == "__main__":
    unittest.main()
