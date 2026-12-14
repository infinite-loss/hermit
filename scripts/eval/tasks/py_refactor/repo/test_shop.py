import unittest

from shop.cart import Cart
from shop.report import summary


class ShopTest(unittest.TestCase):
    def test_total(self):
        c = Cart()
        c.add("pen", 2.0, 3)
        self.assertEqual(c.total(0.1), 6.6)

    def test_summary(self):
        c = Cart()
        c.add("pen", 2.0, 3)
        self.assertIn("total: 6.60", summary(c, 0.1))


if __name__ == "__main__":
    unittest.main()
