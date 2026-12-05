---
description: Assert SDK error behavior independently of diagnostic presentation
globs: "**/tests/**/*.py,**/tests/**/*.cpp,**/test_*.py,**/test_*.cpp"
alwaysApply: false
---

<!--
SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
SPDX-License-Identifier: Apache-2.0
-->

# Testing SDK diagnostics

When testing SDK failures, assert the exception type or run termination and use
structured diagnostics to identify the cause. Prefer diagnostic tokens,
operation and error codes, and the original error message. In Python, inspect
`session.diagnostics` and `diagnostic.detail.error.message` when the detail is
present. In C++, inspect the diagnostic's structured detail before formatting it.

SDK summaries and `format_diagnostic()` output are presentation text. Holoscan
SDK 5.1 wraps diagnostic values at 84 columns and may indent, escape control
characters, or truncate reports. Do not compare entire rendered summaries or
require a multiword phrase to remain on one line in a behavior test. Do not copy
the formatter's width or wrapping algorithm into test assertions.

For example, after capturing the failed session, check its original message:

```python
assert session.termination == hs.RunTermination.FAILED
messages = [
    diagnostic.detail.error.message
    for diagnostic in session.diagnostics
    if diagnostic.token == "RUNTIME_OPERATOR_CALLBACK_FAILED"
    and diagnostic.detail is not None
    and diagnostic.detail.operation == hs.diagnostics.DiagnosticOperation.COMPUTE
]
assert any(
    "Preview requires YUYV images at the configured dimensions" in message
    for message in messages
), session.summary()
```

If rendered text is the only available interface, normalize presentation
whitespace or use whitespace-tolerant matching while retaining enough context
to identify the expected failure. Check the exception type and failure state as
well; an unrelated runtime failure must not satisfy the test. Reserve exact
formatting assertions for tests explicitly checking documented formatter
behavior.

Keep the valid-input test alongside the rejection test. Run the focused test and
its containing suite against the selected SDK installation; syntax or lint
checks alone do not establish runtime compatibility.
