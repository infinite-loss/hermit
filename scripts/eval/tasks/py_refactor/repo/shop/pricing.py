"""Prices for a list of (unit_price, quantity) items."""


def subtotal(items):
    return sum(unit * qty for unit, qty in items)


def price(items, tax):
    """Total including tax, rounded to cents."""
    return round(subtotal(items) * (1 + tax), 2)
