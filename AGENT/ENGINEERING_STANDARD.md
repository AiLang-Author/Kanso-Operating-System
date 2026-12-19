# Kanso Engineering Standard
## Code Style, Hygiene and Computational Discipline

### 1. Purpose

Code exists to solve problems and communicate solutions. It must be understandable, maintainable, auditable and computationally efficient.

Coding standards shall concern themselves with engineering quality rather than subjective formatting preferences.

The objective is maximum comprehension, not minimum character count.

**Do not import code libraries with massive overhead just to avoid writing a few dozen to a hundred lines of code.** Pulling in heavy external dependencies for trivial problems creates an ongoing maintenance, security, and build burden far worse than writing the direct implementation yourself.

### 2. Formatting

- Tabs versus spaces is not an engineering concern.
- Formatting shall be reasonably consistent within an individual source file.
- Use whitespace where it improves comprehension.
- Use explicit delimiters properly to establish scope, precedence and functional boundaries.
- Do not introduce unrelated formatting changes into functional patches.
- Do not enforce arbitrary line-length restrictions at the expense of readability.
- Language-specific syntactic requirements must be respected, but shall not dictate project-wide conventions.

### 3. Control Flow

Flatten code wherever reasonably possible.

- Prefer early returns and guard clauses over deeply nested conditional statements.
- Avoid unnecessary `else` branches following unconditional returns.
- Avoid deeply nested loops and conditional structures.
- Separate independent operations into independently understandable blocks.
- Make termination conditions explicit.
- Do not compress multiple independent operations into a single expression.

A reader should be able to follow the primary execution path without maintaining an unnecessarily complicated mental model of the surrounding control structure.

Nesting must serve the problem, not the programmer's organizational preferences.

### 4. Functional Boundaries

Functions shall have clearly identifiable responsibilities, inputs, outputs and side effects.

- Make dependencies explicit.
- Avoid hidden communication between functions through global state.
- Separate independent responsibilities.
- Avoid unnecessary wrapper functions and forwarding layers.
- Do not fragment a coherent operation into numerous trivial functions merely to satisfy arbitrary function-length requirements.
- Prefer direct function calls over indirect dispatch when indirect dispatch provides no meaningful capability.
- Document ownership and lifetime requirements for resources passed between functions.

Functional decomposition should reduce complexity, not distribute it across additional files.

### 5. Top-Level Code and State

Top-level executable code and mutable global variables shall be minimized or eliminated.

- Initialize subsystem state through explicit initialization functions.
- Perform cleanup through explicit termination functions.
- Declare shared interfaces, types, constants and necessary external state in dedicated headers or their language-specific equivalents.
- Define unavoidable global storage in clearly designated implementation units.
- Do not introduce global mutable state merely to avoid passing function parameters.
- Avoid implicit initialization order dependencies.
- Avoid executable logic in headers unless required by the language or a demonstrated implementation need.

A subsystem's state, initialization, dependencies and ownership should be readily identifiable.

### 6. Mathematics and Numerical Expressions

Mathematics shall be written for comprehension and correctness.

- Document the purpose of mathematical operations.
- Identify units, scaling factors and numerical representations.
- Explicitly parenthesize expressions where precedence could be misunderstood.
- Document nontrivial formulas, approximations and transformations.
- Identify expected numerical ranges and precision requirements.
- Make rounding, truncation, saturation and overflow behavior explicit.
- Explain the origin and purpose of mathematical constants.

Do not depend on the reader memorizing operator precedence tables.

Mathematical expressions should be recognizable as the mathematics they implement.

### 7. Representation Stability

Do not change a value's type, width, signedness or numerical representation without a demonstrable technical requirement.

- Select representations according to the complete computational lifecycle of a value.
- Maintain consistent computational widths across functional boundaries.
- Prefer native-width arithmetic where compact storage is not required.
- Perform necessary narrowing at genuine interface boundaries.
- Distinguish storage representation from computational representation.
- Prefer integer or fixed-point arithmetic where it satisfies the required range, resolution and numerical behavior.
- Avoid repeated conversions between integer and floating-point domains.
- Never introduce casts merely to suppress compiler diagnostics.

Every potentially lossy conversion must have defined behavior.

**Convert at boundaries. Compute in between.**

### 8. No Code Golf

Source code is not a text compression competition.

- Use meaningful identifiers.
- Avoid unnecessarily abbreviated names.
- Avoid obscure language constructs when straightforward alternatives exist.
- Avoid chained assignments and expressions that conceal execution order.
- Avoid nested ternary expressions.
- Avoid macros that conceal substantial executable logic.
- Do not rely on obscure side effects or implicit conversions.
- Do not sacrifice comprehension to reduce source line count.

A longer, immediately understandable implementation is preferable to a shorter implementation requiring reconstruction by the reader.

This does not justify verbosity that introduces unnecessary operations or abstractions.

### 9. Abstraction Discipline

Every abstraction must solve an identifiable problem.

- Do not create abstractions solely to conform to a design pattern.
- Avoid wrapping existing abstractions without providing additional capability.
- Prefer direct access to an existing system facility when an intermediary provides no independent benefit.
- Avoid speculative generalization.
- Do not introduce dependencies to solve trivial problems.
- Reuse existing mechanisms before inventing new ones.
- Consolidate duplicate implementations where their semantics genuinely agree.

An abstraction must remove more complexity than it introduces.

### 10. Comments and Documentation

Comments should communicate information that cannot be immediately established from the code itself.

Document:

- Mathematical operations.
- Architectural decisions.
- Hardware-specific behavior.
- Non-obvious constraints and invariants.
- Resource ownership and lifetime.
- Concurrency requirements.
- Necessary exceptions to engineering standards.
- The reasons behind unusual implementations.

Do not narrate obvious individual instructions.

Comments are part of the implementation and must remain accurate when the implementation changes.

### 11. Computational Discipline

Compute, memory, bandwidth and storage are finite resources.

- Avoid unnecessary allocations, copies and conversions.
- Avoid redundant computation.
- Avoid unnecessary movement of data between subsystems.
- Prefer predictable resource lifetimes.
- Avoid polling where event-driven mechanisms adequately solve the problem.
- Avoid introducing permanent background services for occasional operations.
- Measure performance rather than assuming that additional abstractions are inexpensive.
- Preserve correctness while reducing computational overhead.

The operating system exists to make resources available to applications, not to consume those resources unnecessarily.

### 12. Code Review

Code review shall prioritize:

1. Correctness.
2. Comprehension.
3. Clear functional boundaries.
4. Representation stability.
5. Resource ownership and safety.
6. Computational efficiency.
7. Maintainability.
8. Architectural necessity.

Subjective formatting preferences shall not obstruct otherwise correct and maintainable contributions.

Every reviewer and implementing agent should consider whether the proposed solution introduces complexity that the problem itself does not require.

### 13. Feature and Resource Lifecycle

Every persistent service, feature, cache, dependency and background task must have a defined purpose, resource budget and lifecycle. Features that no longer justify their complexity or resource consumption should be simplified or removed.

### 14. Performance Evidence

Optimization decisions shall be supported by representative measurements, architectural analysis or demonstrable computational savings. Evaluate execution time, memory consumption, allocation frequency, startup latency and idle resource usage where applicable. Do not introduce speculative complexity solely to improve synthetic benchmark results.

Floating-point arithmetic, narrow storage representations and indirect dispatch all have legitimate applications. The requirement is justification, not prohibition.

### Governing Principle

**Make the implementation as simple as the problem permits, without making the problem harder to understand.**
