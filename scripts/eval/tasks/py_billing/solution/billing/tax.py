"""Tax rates per category, in percent."""
from .money import percent_of

RATES = {
    "standard": "8.25",
    "food": "2.5",
    "exempt": "0",
}


def tax_for(net_cents, category):
    if category not in RATES:
        raise KeyError(f"unknown tax category {category!r}")
    return percent_of(net_cents, RATES[category])
