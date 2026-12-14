import unittest

from lru import LRUCache


class Hidden(unittest.TestCase):
    def test_capacity(self):
        for bad in (0, -1):
            with self.assertRaises(ValueError):
                LRUCache(bad)

    def test_eviction_order(self):
        c = LRUCache(2)
        c.put("a", 1)
        c.put("b", 2)
        self.assertEqual(c.get("a"), 1)
        c.put("c", 3)  # evicts b
        self.assertIsNone(c.get("b"))
        self.assertEqual(c.get("missing", 7), 7)
        self.assertEqual(c.evictions, 1)
        self.assertEqual(list(c.keys()), ["a", "c"])

    def test_update_and_contains(self):
        c = LRUCache(2)
        c.put("a", 1)
        c.put("b", 2)
        c.put("a", 10)  # update makes a most recent, no eviction
        self.assertEqual(c.evictions, 0)
        self.assertEqual(len(c), 2)
        self.assertTrue("b" in c)  # must not refresh b
        c.put("c", 3)  # evicts b
        self.assertFalse("b" in c)
        self.assertEqual(c.get("a"), 10)
        self.assertEqual(list(c.keys()), ["c", "a"])

    def test_capacity_one(self):
        c = LRUCache(1)
        for i in range(5):
            c.put(i, i)
        self.assertEqual(len(c), 1)
        self.assertEqual(c.evictions, 4)
        self.assertEqual(c.get(4), 4)

    def test_falsy_values(self):
        c = LRUCache(2)
        c.put("z", 0)
        c.put("n", None)
        self.assertEqual(c.get("z", 5), 0)
        self.assertIsNone(c.get("n", 5))
        self.assertTrue("n" in c)


if __name__ == "__main__":
    unittest.main()
