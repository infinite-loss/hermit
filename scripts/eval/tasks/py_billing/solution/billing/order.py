from .money import percent_of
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
    def __init__(self, customer, coupons=None):
        self.customer = customer
        self.lines = []
        self.coupons = list(coupons) if coupons else []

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

    def line_figures(self, line):
        gross = line.gross
        discount = sum(percent_of(gross, c.percent) for c in self.coupons if c.applies_to(line.product))
        discount = min(discount, gross)
        net = gross - discount
        tax = tax_for(net, line.product.category)
        return {"gross": gross, "discount": discount, "net": net, "tax": tax, "total": net + tax}

    def totals(self):
        figures = [self.line_figures(line) for line in self.lines]
        return {
            "subtotal": sum(f["gross"] for f in figures),
            "discount": sum(f["discount"] for f in figures),
            "tax": sum(f["tax"] for f in figures),
            "total": sum(f["total"] for f in figures),
        }
