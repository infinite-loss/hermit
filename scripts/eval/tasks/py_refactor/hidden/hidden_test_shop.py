import inspect
import unittest

from shop import pricing
from shop.cart import Cart
from shop.report import summary


class Hidden(unittest.TestCase):
    def cart(self):
        c = Cart()
        c.add("pen", 2.0, 3)
        c.add("pad", 4.0)
        return c

    def test_rates(self):
        self.assertEqual(pricing.TAX_RATES, {"us-ca": 0.0725, "us-or": 0.0, "de": 0.19})

    def test_price(self):
        self.assertEqual(pricing.price([(10.0, 1)], "de"), 11.9)
        self.assertEqual(pricing.price([(10.0, 1)], region="us-or"), 10.0)
        self.assertEqual(pricing.price([(9.99, 3)], "us-ca"), 32.14)
        self.assertNotIn("tax", inspect.signature(pricing.price).parameters)

    def test_unknown_region(self):
        with self.assertRaises(ValueError) as ctx:
            pricing.price([(1.0, 1)], "mars")
        self.assertIn("mars", str(ctx.exception))
        with self.assertRaises(ValueError):
            self.cart().total("mars")

    def test_cart_and_report(self):
        c = self.cart()
        self.assertEqual(c.total("de"), 11.9)
        self.assertEqual(c.total(region="us-or"), 10.0)
        text = summary(c, "de")
        self.assertTrue(text.splitlines()[0].startswith("Order summary (de)"))
        self.assertIn("total: 11.90", text)
        self.assertIn("subtotal: 10.00", text)
        self.assertIn("pen x3: 6.00", text)
        self.assertIn("total: 10.00", summary(c, region="us-or"))

    def test_quantity_validation_kept(self):
        with self.assertRaises(ValueError):
            Cart().add("x", 1.0, 0)


if __name__ == "__main__":
    unittest.main()
