class PercentOff:
    """A percentage off every product of the given categories (all products if None)."""

    def __init__(self, code, percent, categories=None):
        self.code = code
        self.percent = str(percent)
        self.categories = None if categories is None else frozenset(categories)

    def applies_to(self, product):
        return self.categories is None or product.category in self.categories

    def __repr__(self):
        return f"PercentOff({self.code!r}, {self.percent!r})"
