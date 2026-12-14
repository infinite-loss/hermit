"""Prices for a list of (unit_price, quantity) items."""

TAX_RATES = {"us-ca": 0.0725, "us-or": 0.0, "de": 0.19}


def subtotal(items):
    return sum(unit * qty for unit, qty in items)


def price(items, region):
    """Total including the region's tax, rounded to cents."""
    if region not in TAX_RATES:
        raise ValueError(f"unknown region: {region}")
    return round(subtotal(items) * (1 + TAX_RATES[region]), 2)
