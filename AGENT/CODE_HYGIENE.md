## Code Hygiene Policy: Representation Stability

### Fundamental rule

Do not change a value's type, width, signedness or numerical representation without a demonstrable technical requirement.

Select the appropriate representation for the complete computational lifecycle of a value, rather than independently selecting representations at each intermediate operation.

### Engineering requirements

1. **Maintain consistent widths.** Values representing the same logical quantity should retain the same width throughout a computational pipeline.

2. **Preserve signedness.** Select signed or unsigned representations according to the semantics of the quantity, not incidental implementation conventions.

3. **Convert at boundaries.** Narrowing and representation changes should occur at genuine architectural boundaries, including hardware registers, serialization formats, network protocols and externally defined ABIs.

4. **Prefer native-width arithmetic.** Where memory density is not a demonstrated requirement, favor representations appropriate to the target processor's native computational width.

5. **Avoid unnecessary floating-point conversion.** Use integer or fixed-point arithmetic when the required range, resolution and numerical behavior can be satisfied by those representations.

6. **Make information loss explicit.** Every potentially lossy conversion must have defined overflow, truncation, saturation or rounding behavior.

7. **Separate storage representation from computational representation.** Compact storage does not require compact intermediate arithmetic. Decode once, compute consistently, and encode once.

8. **Do not introduce casts merely to silence compiler diagnostics.** Investigate and resolve the underlying representation mismatch.

### Code review standard

Every explicit representation change should answer three questions:

- Why is this conversion necessary?
- Why must it occur here?
- What happens when the value exceeds the destination's representable range?

If these questions cannot be answered, the conversion should be removed or the surrounding representation reconsidered.

### Rationale

Unnecessary representation changes increase computational overhead, constrain compiler optimization, complicate numerical reasoning and expand the potential defect surface.

Representation stability is a correctness, performance and maintainability requirement.

**Convert at boundaries. Compute in between.**
