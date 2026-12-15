from .tax import tax_for


class Line:
    def __init__(self, product, qty):
        if qty <= 0:
            raise ValueError("quantity must be positive")
        self.product = product
        self.qty = qty

    @property
    def gross(self):
        return self.product.price * self.qty


class Order:
    def __init__(self, customer, coupons=[]):
        self.customer = customer
        self.lines = []
        self.coupons = coupons

    def add(self, product, qty=1):
        for line in self.lines:
            if line.product.sku == product.sku:
                line.qty += qty
                return line
        line = Line(product, qty)
        self.lines.append(line)
        return line

    def apply_coupon(self, coupon):
        if any(c.code == coupon.code for c in self.coupons):
            raise ValueError(f"coupon {coupon.code} already applied")
        self.coupons.append(coupon)

    def totals(self):
        subtotal = sum(line.gross for line in self.lines)
        # Discount per coupon on the eligible part of the order.
        discount = 0
        for coupon in self.coupons:
            eligible = sum(line.gross for line in self.lines if coupon.applies_to(line.product))
            discount += int(eligible * float(coupon.percent) / 100)
        # Tax per category on that category's share.
        tax = 0
        by_category = {}
        for line in self.lines:
            by_category[line.product.category] = by_category.get(line.product.category, 0) + line.gross
        for category, amount in by_category.items():
            tax += tax_for(amount, category)
        total = subtotal - discount + tax
        return {"subtotal": subtotal, "discount": discount, "tax": tax, "total": total}
