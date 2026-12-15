# Pricing rules

All money is integer cents. Percentages are applied with `money.percent_of`, which rounds
half-up to the cent.

Every amount is computed **per order line**, then summed:

1. `gross = unit price × quantity`
2. `discount` = the sum, over every coupon applied to the order that applies to the line's
   product, of `percent_of(gross, coupon.percent)`, each coupon rounded on its own.
   A line's discount never exceeds its gross.
3. `net = gross − discount`
4. `tax = percent_of(net, rate)` with the rate of the product's tax category (`tax.RATES`).
   Tax is always charged on the discounted amount.
5. `line total = net + tax`

Order figures are sums of the line figures: `subtotal = Σ gross`, `discount = Σ discount`,
`tax = Σ tax`, `total = Σ line total`. The invoice shows the same line figures, so its lines
always add up to the order total.

A coupon code can be applied to an order once; applying it again raises `ValueError`.
Coupons belong to the order they were applied to and never affect another order.
