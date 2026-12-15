from .money import fmt, percent_of
from .tax import tax_for


def invoice_lines(order):
    """One dict per order line: sku, name, qty, gross, discount, net, tax, total (cents)."""
    rows = []
    for line in order.lines:
        gross = line.gross
        discount = sum(percent_of(gross, c.percent) for c in order.coupons if c.applies_to(line.product))
        net = gross - discount
        tax = tax_for(net, line.product.category)
        rows.append({"sku": line.product.sku, "name": line.product.name, "qty": line.qty, "gross": gross,
                     "discount": discount, "net": net, "tax": tax, "total": net + tax})
    return rows


def render_invoice(order):
    out = [f"Invoice for {order.customer}"]
    for r in invoice_lines(order):
        out.append(f"{r['qty']:>3} x {r['name']:<20} {fmt(r['total']):>10}")
    t = order.totals()
    out.append(f"{'Total':<26} {fmt(t['total']):>10}")
    return "\n".join(out)
