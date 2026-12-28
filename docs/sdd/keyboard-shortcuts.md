# Managed labwc keyboard shortcuts

The [M13 integration design](../../../docs/sdd/keyboard-shortcuts.md) defines
the shared profile and the ownership decision for Desktop and stock labwc.
The adapter consumes installed Config and System Services Compositor packages.
It reads the profile only when rendering or checking a private session XML
file. Missing and disabled profiles leave native keyboard configuration intact.

## XML projection

Every render starts from the selected native file. When enabled, remove
keybinds and default markers from every keyboard group, preserving attributes,
non-binding children, mouse configuration and rules. Insert one `<default/>`
followed by the effective overrides from System Services. An actionless
`<keybind>` clears a default after labwc replaces earlier duplicates. This
ordering prevents labwc from restoring implicit defaults for an empty set.
The managed W-Return override executes `holonight-shortcut terminal` in
place of the inherited `lab-sensible-terminal`. Reassignment and disablement
clear that inherited key even when no other override uses it.
Leave layout-dependent matching off so labwc uses its physical key lookup.

The adapter creates action attributes with Qt XML APIs. User commands and
desktop entries stay in the profile. Generated Execute actions reference
only fixed commands or the dispatch helper and a validated identifier.
The adapter reports inactive combinations as conflicts. Profile errors
abort rendering before publication.

## Reload and verification

The `labwc-shortcuts` capability advertises `labwc-render --require-reload`.
Use it on explicit changes to require the existing managed service PID check
and successful reload. The adapter holds its state lock through publication
and reload, and restores the previous files and state on failure. A successful
service reload confirms dispatch of the reload request. labwc has no positive
acknowledgement that every action was accepted.

The CLI suite checks both variants, reset, disabled profiles, stale PIDs,
failed reload, deterministic regeneration, and preservation of native XML.
With wlrctl installed, run each headless activation probe independently.
Set HELPER to the built Shell holonight-shortcut executable.

```sh
python3 tests/labwc_shortcuts_smoke.py build/dev/holonight-appearance-adapter /usr/bin/labwc labwc "$HELPER"
python3 tests/labwc_shortcuts_smoke.py build/dev/holonight-appearance-adapter /usr/lib/holonight-wm/labwc desktop "$HELPER"
```

The probe uses a private Wayland socket, a disposable configuration and a
service stub that sends SIGHUP to the test compositor. It checks activation
through both alternatives, literal argument handling, desktop entry launch
and restoration of a personal binding after a live reload.
