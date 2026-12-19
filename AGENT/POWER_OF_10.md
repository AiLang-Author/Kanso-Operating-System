# Additional Reading: The Power of 10 (NASA / JPL)

**Attribution:** Created in 2006 by **Gerard J. Holzmann** of **NASA's Jet Propulsion Laboratory (JPL)** (*"The Power of 10: Rules for Developing Safety-Critical Code"*, IEEE Computer, June 2006) to make safety-critical C code reliable, readable, and verifiable by static analysis tools.

Original specification: [Gerard Holzmann's Power of Ten PDF](https://spinroot.com/gerard/pdf/P10.pdf)

## The 10 Rules

1. **Restrict control flow.** Avoid complex flow constructs like `goto`, `setjmp`, `longjmp`, and direct or indirect recursion so code execution paths remain predictable and easy to analyze.
2. **Give all loops a fixed upper bound.** Every loop must have a statically provable upper limit on iterations to prevent runaway code or infinite loops.
3. **Avoid dynamic memory allocation after initialization.** Do not use heap allocation (such as `malloc` or `free`) once system startup finishes, eliminating memory leaks, fragmentation, and mid-mission out-of-memory errors.
4. **Limit functions to a single printed page.** Keep functions short—roughly 60 lines maximum—so each routine remains a single, easily understood logical unit.
5. **Use a minimum of two assertions per function.** Add side-effect-free runtime assertions to verify anomalous conditions, parameter boundaries, and return assumptions.
6. **Declare data objects at the smallest possible scope.** Keep variables strictly localized to hide data and prevent unintended state changes across unrelated functions.
7. **Check all return values and parameters.** Every calling function must validate non-void return values (or explicitly cast them to `(void)` when intentionally ignored), and every function must check the validity of its input parameters.
8. **Limit preprocessor usage.** Restrict the preprocessor to header file inclusion (`#include`) and simple constant macros, avoiding token pasting, variable argument lists, recursive macros, and excessive conditional compilation (`#ifdef`).
9. **Restrict pointer usage.** Allow no more than one level of pointer dereferencing (e.g., `*ptr` is permitted, `**ptr` is not), do not hide dereferences inside macros or `typedef`s, and ban function pointers completely.
10. **Compile with all warnings enabled and zero static analyzer issues.** Build code from day one at the compiler's most pedantic warning level and run daily static analysis checks until both produce zero warnings.
