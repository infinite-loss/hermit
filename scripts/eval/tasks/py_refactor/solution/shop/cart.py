from shop import pricing


class Cart:
    def __init__(self):
        self.items = []  # (name, unit_price, quantity)

    def add(self, name, unit_price, quantity=1):
        if quantity < 1:
            raise ValueError("quantity must be positive")
        self.items.append((name, unit_price, quantity))

    def total(self, region):
        return pricing.price([(u, q) for _, u, q in self.items], region)
