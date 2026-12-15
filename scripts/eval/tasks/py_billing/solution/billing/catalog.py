from dataclasses import dataclass


@dataclass(frozen=True)
class Product:
    sku: str
    name: str
    price: int        # unit price in cents
    category: str     # tax category, a key of tax.RATES
