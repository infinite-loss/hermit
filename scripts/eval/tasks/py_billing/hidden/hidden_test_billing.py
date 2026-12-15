"""Hidden checks for the billing task; expected values follow docs/PRICING.md."""
import random
import unittest
from decimal import Decimal, ROUND_HALF_UP

from billing import Order, PercentOff, Product, invoice_lines

RATES = {"standard": "8.25", "food": "2.5", "exempt": "0"}


def pct(cents, p):
    return int((Decimal(cents) * Decimal(p) / 100).to_integral_value(ROUND_HALF_UP))


def expected(lines, coupons):
    """lines: [(product, qty)] -> per-line figures and totals, straight from the rules."""
    rows = []
    for product, qty in lines:
        gross = product.price * qty
        discount = min(gross, sum(pct(gross, c.percent) for c in coupons if c.applies_to(product)))
        net = gross - discount
        tax = pct(net, RATES[product.category])
        rows.append({"gross": gross, "discount": discount, "net": net, "tax": tax, "total": net + tax})
    totals = {"subtotal": sum(r["gross"] for r in rows), "discount": sum(r["discount"] for r in rows),
              "tax": sum(r["tax"] for r in rows), "total": sum(r["total"] for r in rows)}
    return rows, totals


P = [Product("A1", "Apple", 45, "food"), Product("B2", "Bread", 333, "food"),
     Product("L1", "Lamp", 2999, "standard"), Product("C1", "Cable", 1249, "standard"),
     Product("K1", "Book", 1795, "exempt"), Product("M1", "Mug", 999, "standard")]


class Hidden(unittest.TestCase):
    def check(self, lines, coupons):
        order = Order("x")
        for product, qty in lines:
            order.add(product, qty)
        for c in coupons:
            order.apply_coupon(c)
        rows, totals = expected(lines, coupons)
        self.assertEqual(order.totals(), totals)
        got = invoice_lines(order)
        self.assertEqual([{k: r[k] for k in ("gross", "discount", "net", "tax", "total")} for r in got], rows)
        self.assertEqual(sum(r["total"] for r in got), order.totals()["total"])

    def test_percent_coupon_rounds_per_line(self):
        self.check([(P[0], 3), (P[1], 1), (P[2], 1)], [PercentOff("TEN", "10")])

    def test_category_coupon_and_tax_after_discount(self):
        self.check([(P[2], 2), (P[3], 3), (P[1], 5)], [PercentOff("ELEC", "15", ["standard"])])

    def test_stacked_coupons_rounded_separately(self):
        self.check([(P[3], 1), (P[5], 3)], [PercentOff("A", "12.5"), PercentOff("B", "7.5")])

    def test_discount_never_exceeds_gross(self):
        self.check([(P[5], 1), (P[0], 2)], [PercentOff("BIG", "70"), PercentOff("MORE", "50")])

    def test_random_orders(self):
        rng = random.Random(1234)
        for _ in range(60):
            lines = [(p, rng.randint(1, 7)) for p in rng.sample(P, rng.randint(1, len(P)))]
            coupons = [PercentOff(f"C{i}", rng.choice(["5", "10", "12.5", "33", "17.25"]),
                                  rng.choice([None, ["food"], ["standard", "exempt"]])) for i in range(rng.randint(0, 2))]
            self.check(lines, coupons)

    def test_coupons_do_not_leak_between_orders(self):
        first = Order("ann")
        first.add(P[2])
        first.apply_coupon(PercentOff("HALF", "50"))
        second = Order("bob")
        second.add(P[2])
        self.assertEqual(second.totals()["discount"], 0)
        third = Order("cy")
        third.add(P[2])
        third.apply_coupon(PercentOff("HALF", "50"))  # same code, different order: allowed
        self.assertEqual(third.totals()["discount"], 1500)

    def test_coupon_once_per_order(self):
        order = Order("ann")
        order.apply_coupon(PercentOff("X", "5"))
        with self.assertRaises(ValueError):
            order.apply_coupon(PercentOff("X", "10"))

    def test_existing_tests_still_pass(self):
        import tests.test_billing as t
        result = unittest.TextTestRunner(verbosity=0, stream=open("/dev/null", "w")).run(
            unittest.defaultTestLoader.loadTestsFromModule(t))
        self.assertTrue(result.wasSuccessful())


if __name__ == "__main__":
    unittest.main()
