# KansoOS Mission Statement

KansoOS exists to give you a fast, private personal computer that simply works.

Modern operating systems have become noisy, intrusive, and needlessly complicated. KansoOS pairs a clean, responsive desktop and simple point-and-click utilities with broad hardware support, a one-click App Store that welcomes third-party and commercial software, and built-in **App Jail** protection that keeps your files and personal data safe from spying or data manipulation.

**No telemetry. No forced cloud accounts. No hacky workarounds—just an operating system built around the person using it.**

## Core Engineering Ethos
- **Make the implementation as simple as the problem permits**, without making the problem harder to understand.
- **Convert at boundaries. Compute in between.** Do not change value types, widths, or signedness without a demonstrable technical requirement.
- **Do not import code libraries with massive overhead** to avoid writing a few dozen to a hundred lines of direct code.
- **Every component must justify its existence**—every persistent service, cache, dependency, and abstraction needs a defined purpose, resource budget, and lifecycle.
