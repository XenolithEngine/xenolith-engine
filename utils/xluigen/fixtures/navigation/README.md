# Navigation and event fixture

The parent [navigation-project.json](../navigation-project.json) reuses the minimal
home/form/modal documents and adds a clipped surface overlay and an independent
control page. The surface deliberately extends 48 units beyond its mount to check
that clipping and input leave the system rail available. It keeps the minimal fixture's two-page contract unchanged.

`tests/uigen/navigation` exercises the C++ host and native semantic callbacks.
`tests/window/uigen-navigation-check.py` sends native input to the navigation window
variant. `tests/uigen/navigation-browser.cjs` drives the canonical preview in Chromium.
Both input drivers consume [navigation-scenarios.json](../../../../tests/uigen/navigation-scenarios.json).
The control page supplies change/submit bindings without application services;
its password field is never read into traces or reports.
