# HoloNight Appearance Adapters

Consumers and projections for HoloNight's semantic appearance contract. The installed
`holonight-appearance-adapter` applies accepted GTK Tier 1 outputs through GSettings and
owned GTK settings keys, plus KDE `kdeglobals` entries when KF6 Config is available.
The CTV-005 and CTV-006 palette/probe artifacts remain non-installed discovery evidence.

```sh
holonight-appearance-adapter apply --appearance ~/.config/holonight/appearance.toml --json
holonight-appearance-adapter status --json
holonight-appearance-adapter status --appearance ~/.config/holonight/appearance.toml --json
holonight-appearance-adapter revert --json
holonight-appearance-adapter query --appearance ~/.config/holonight/appearance.toml --field cursor-theme
```

See [the CTV-005 SDD](docs/sdd/ctv-005-semantic-consumer/SPEC.md) for the
contract, evidence, applicability matrix, and handoffs.

See [the CTV-006 SDD](docs/sdd/ctv-006-gtk-palette/SPEC.md) for the independent
GTK-major mappings, compatibility evidence, limitations, and recommendations.

See [the CTV-101 SDD](docs/sdd/ctv-101-production-adapter/SPEC.md) for the production
CLI protocol, output ownership, recovery, and fallback contract.

The opt-in [labwc Accent theme](docs/labwc-theme.md) synchronizes colors and UI
fonts for window titles when `HoloNight` is selected in `rc.xml`. Installation includes a generated
default dark fallback; see the guide for XML enablement, override conflicts,
custom configuration directories, recovery, and visual smoke tests.

The [managed keyboard projection](docs/sdd/keyboard-shortcuts.md) applies
the Shortcuts profile to private Desktop and stock labwc sessions. It requires
installed HoloNightConfig and HoloNightSystemServices Compositor packages.

## Dependency preparation and local CI

Production requires Qt >=6.11, JSON-GLib, GIO and KConfig. `BUILD_KCONFIG=OFF`
preserves KDE-unavailable reporting without discovering or linking KConfig.
`BUILD_GTK_PROBES` defaults OFF; enabling it requires GTK3 and GTK4 even without
tests. Tests require installed GTest >=1.14 CONFIG with `gtest` and `gtest_main`,
without GMock. Probe tests additionally require `xvfb-run` and `dbus-run-session`.

With installed providers, run the native build and tests from this checkout.

```sh
task build
task test
```

Use `task format` for the pinned formatter, `task check` for container acceptance
and `task check:integration` for Release staging and the minimal build. See
[DEVELOPMENT.md](DEVELOPMENT.md) for provider preparation and build options.

## Ownership and recovery

Explicit Settings Save and Reapply use `apply --policy replace`; other callers
use the default `preserve` policy. Replacement stores durable before-images under
`$XDG_STATE_HOME/holonight/appearance-backup-*` (default `~/.local/state/holonight`).
`revert` restores the previous appearance while preserving later manual edits and
releasing ownership of changed or deleted values.

If a backend is unavailable, the CLI reports degraded success and keeps its
ownership entries. Run `revert --json` again after restoring access. Read,
parse and write errors produce a nonzero exit. Revert still processes accessible
outputs and saves the remaining entries. If saving fails, the adapter attempts
to undo the completed changes.

GSettings restoration resets inherited values and restores explicit strings
exactly. New entries record `original_user_set`. Older entries without this
flag restore the saved string explicitly. Replacement backups pair the original
`gsettings.json` value map with `gsettings-presence.json`.

On apply failure, inspect `outputs` for individual `rollback/` errors and
`state` persistence errors. Keep the reported backup and any labwc recovery
journal until recovery succeeds. The next operation that takes the state lock
attempts labwc recovery. Resolve conflicting external edits before retrying.
Only labwc has a durable interrupted-update journal. See the
[reliability design](docs/sdd/adapter-reliability/DESIGN.md) and the
[labwc recovery guide](docs/labwc-theme.md).
