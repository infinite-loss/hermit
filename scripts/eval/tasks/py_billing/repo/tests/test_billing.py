import unittest

from billing import Order, PercentOff, Product, render_invoice
from billing.money import fmt, parse, percent_of

APPLE = Product("A1", "Apple", 50, "food")
LAMP = Product("L1", "Desk lamp", 2999, "standard")


class MoneyTest(unittest.TestCase):
    def test_parse_and_fmt(self):
        self.assertEqual(parse("12.34"), 1234)
        self.assertEqual(fmt(1234), "12.34")
        self.assertEqual(fmt(5), "0.05")

    def test_percent_rounds_half_up(self):
        self.assertEqual(percent_of(10, "25"), 3)


class OrderTest(unittest.TestCase):
    def test_simple_order(self):
        order = Order("ann")
        order.add(LAMP)
        self.assertEqual(order.totals(), {"subtotal": 2999, "discount": 0, "tax": 247, "total": 3246})

    def test_invoice_renders(self):
        order = Order("ann")
        order.add(APPLE, 4)
        self.assertIn("Invoice for ann", render_invoice(order))


if __name__ == "__main__":
    unittest.main()
