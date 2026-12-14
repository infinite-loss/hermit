from shop import pricing


def summary(cart, tax):
    lines = ["Order summary"]
    for name, unit, qty in cart.items:
        lines.append(f"  {name} x{qty}: {unit * qty:.2f}")
    lines.append(f"  subtotal: {pricing.subtotal([(u, q) for _, u, q in cart.items]):.2f}")
    lines.append(f"  total: {cart.total(tax):.2f}")
    return "\n".join(lines)
