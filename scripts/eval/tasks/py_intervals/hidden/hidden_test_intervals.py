import unittest

from intervals import insert, merge, total_length
from scheduler import free_slots


class Hidden(unittest.TestCase):
    def test_merge(self):
        self.assertEqual(merge([]), [])
        self.assertEqual(merge([(5, 8), (1, 3), (2, 4)]), [(1, 4), (5, 8)])
        self.assertEqual(merge([(1, 2), (2, 3)]), [(1, 3)])
        self.assertEqual(merge([(1, 10), (2, 3)]), [(1, 10)])
        self.assertEqual(merge([(4, 4), (1, 2)]), [(1, 2), (4, 4)])
        self.assertEqual(merge([[3, 5], [1, 2]]), [(1, 2), (3, 5)])

    def test_merge_does_not_mutate(self):
        data = [(5, 8), (1, 3), (2, 4)]
        merge(data)
        self.assertEqual(data, [(5, 8), (1, 3), (2, 4)])

    def test_merge_invalid(self):
        with self.assertRaises(ValueError):
            merge([(3, 1)])

    def test_insert(self):
        data = [(1, 2), (6, 9)]
        self.assertEqual(insert(data, (2, 6)), [(1, 9)])
        self.assertEqual(insert(data, (3, 4)), [(1, 2), (3, 4), (6, 9)])
        self.assertEqual(data, [(1, 2), (6, 9)])
        with self.assertRaises(ValueError):
            insert(data, (5, 4))

    def test_total_length(self):
        self.assertEqual(total_length([]), 0)
        self.assertEqual(total_length([(1, 3), (2, 6), (10, 11)]), 6)

    def test_free_slots(self):
        self.assertEqual(free_slots([(10, 12), (9, 10), (14, 15)], 8, 17), [(8, 9), (12, 14), (15, 17)])
        self.assertEqual(free_slots([], 8, 17), [(8, 17)])


if __name__ == "__main__":
    unittest.main()
