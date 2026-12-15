"""Money helpers. All amounts are integer cents."""
from decimal import Decimal, ROUND_HALF_UP


def parse(text):
    """'12.34' -> 1234"""
    return int((Decimal(text) * 100).to_integral_value(ROUND_HALF_UP))


def fmt(cents):
    """1234 -> '12.34'"""
    sign = "-" if cents < 0 else ""
    cents = abs(cents)
    return f"{sign}{cents // 100}.{cents % 100:02d}"


def percent_of(cents, percent):
    """percent (a string or Decimal such as '8.25') of an amount, rounded half-up to the cent."""
    value = Decimal(cents) * Decimal(str(percent)) / 100
    return int(value.to_integral_value(ROUND_HALF_UP))
