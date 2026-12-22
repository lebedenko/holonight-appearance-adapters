# HoloNight labwc theme

The adapter owns the Accent window-decoration theme and its specialized control
artwork. Qt supplies the semantic colors and resolved UI fonts; this component
does not maintain a second palette. Managed HoloNight Desktop and HoloNight (labwc) inherit
the theme for both packaged and personal configurations.

## Managed appearance

JSON v1 capability `labwc-managed-appearance` enables `labwc-render --appearance PATH --json`.
The adapter reads `HOLONIGHT_LABWC_CONFIG_DIR/rc.xml` and atomically writes only
the session copy named by `HOLONIGHT_LABWC_EFFECTIVE_CONFIG`. The value `native`
disables synchronization. Apply and Reapply share this renderer. Status compares
the copy against the same projection. Explicit titlebar edits still target the source.

A leading global font sets the UI family and point size for titles, menus and
the switcher. Later native declarations win per field. Unchanged legacy font
values are omitted from the copy while their ownership records remain intact.
An explicit theme or icon overrides just that field. Only HoloNight selects
asset generation. Native overrides remain in force even during replacement.
Shell requests `--reload-native` for changes to menu or override files. Changes
share the existing UWSM PID validation and transaction lock.

## Standalone installation and configuration

Build and install the adapter normally. CMake generates the default dark theme
from Qt's default resolved appearance and installs `themerc` and 36 SVGs below
`${CMAKE_INSTALL_DATADIR}/themes/HoloNight/labwc/`. The XML example is installed
below `${CMAKE_INSTALL_DATADIR}/doc/HoloNightAppearanceAdapters/`. Prefixes and
`DESTDIR` are honored; installation creates no user configuration. Cross compiling
requires a runnable generator, as this build executes the semantic Qt resolver.

Back up your `rc.xml` and `themerc-override` before enabling the theme. Merge
[labwc-theme.xml](labwc-theme.xml) into your existing `<theme>` section; do not
replace your complete configuration with the example. The example layout is
`:iconify,max,close`, with no application icon. Decoration layout, corner radius,
shadows, and maximized decoration policy stay user-managed in XML. Client-side
decoration policy is unchanged.

Review your `themerc-override` and manually remove superseded colors and geometry.
Overrides take precedence over the theme. `apply` and `status` report overlapping
keys, including wildcard keys, and always preserve that file. Keep unrelated
settings and your backup.

```sh
holonight-appearance-adapter apply --appearance ~/.config/holonight/appearance.toml --json
labwc --reconfigure
holonight-appearance-adapter status --appearance ~/.config/holonight/appearance.toml --json
```

The generated synchronized theme lives below
`${XDG_DATA_HOME:-~/.local/share}/themes/HoloNight/labwc/`, ahead of the installed
fallback in labwc's theme search. A custom installation prefix must be discoverable
through labwc's theme search paths / `XDG_DATA_DIRS`. Theme selection, override
precedence, and state filenames follow the [labwc theme manual](https://labwc.github.io/labwc-theme.5.html).

For sessions using `labwc -C DIR`, pass `--labwc-config DIR` to `apply`, `status`,
and `revert`. Otherwise the adapter reads the first `rc.xml` found in
`HOLONIGHT_LABWC_CONFIG_DIR` when supplied by a managed session, then
`${XDG_CONFIG_HOME:-~/.config}/labwc` and then the colon-separated
`${XDG_CONFIG_DIRS:-/etc/xdg}` locations, matching ordinary labwc configuration
lookup. Put a writable copy of a system `rc.xml` in your user configuration before
using font synchronization. The adapter does not create `rc.xml`. Configurations
using `--merge-config` or a separate `-c FILE` should use a single effective
`rc.xml` in an explicit configuration directory for synchronization.

## Projection and ownership

Title surfaces are solid window surfaces. Active borders use the selected accent;
inactive borders are neutral. Titles are left-aligned, inactive controls subdued.
Buttons have 30×30 logical-pixel targets, centered 14-pixel glyph canvases, 2-pixel
spacing, 6-pixel hover radii, and titlebar padding of 10 horizontal / 2 vertical
pixels. The resulting titlebar is approximately 34 pixels, growing for taller
fonts. Active/inactive shadows are 48/24 pixels. Menu and OSD colors use the same
semantic appearance. The mockup's perimeter gradient is represented by a solid
accent border.

Every active/inactive and hover state is provided for minimize, maximize, restore,
close, menu, shade/unshade, and all-desktops toggles. SVGs use explicit colors,
1.5-pixel rounded strokes, and labwc's state-specific filenames. Close hover uses
semantic error/error-foreground colors; other hover backgrounds use hover surface.

In standalone mode, `ActiveWindow`, `InactiveWindow`, `MenuItem` and `MenuHeader` font `name` and
`size` values are updated. All four places follow resolved `ui_font` and `ui_font_size`; decorative title-font
settings do not affect server-side decorations. UI points convert to logical pixels at 96 DPI, rounded to the nearest integer
(e.g. 10 pt → 13 px, 18 pt → 24 px). OSD fonts, font weights/slants, comments,
and other settings are retained. XML formatting may change.

The existing JSON v1 protocol and supported statuses/modes remain unchanged.
Generated files and font values are recorded alongside GTK/KDE ownership in
`${XDG_STATE_HOME:-~/.local/state}/holonight/appearance-adapters.json`. Unowned
existing assets are not adopted except for a complete, byte-for-byte unchanged
default fallback installed at the synchronized path (e.g. a `~/.local` prefix); its
original files are retained for revert; modified managed assets or fonts produce a
`conflict` and block the labwc update as a unit. Changing config/data paths while
outputs remain owned also conflicts: revert using the original paths first.
Malformed XML is preserved and reported as a conflict; other adapters can still run.

A process lock serializes adapter operations. The entire theme is staged on the
same filesystem before directory replacement. Failed theme/font/state writes roll
back changes through the existing transaction. A durable labwc before-image journal
recovers an interrupted apply on the next operation; external edits during recovery
are preserved and reported as errors. The journal remains available until recovery
can succeed. Revert writes are rolled back if saving the updated ownership state fails.

After a successful labwc change, the adapter reloads the active UWSM user unit
`wayland-wm@labwc.service` when its main PID matches `LABWC_PID`. Standalone
sessions use SIGHUP after checking the process owner and executable. Reload
failures report `unavailable` and retain the generated assets. An unchanged apply
does not reload.

## Disable and recover

Switching the XML name away from `HoloNight` stops subsequent synchronization.
To remove managed outputs, run:

```sh
holonight-appearance-adapter revert --json
# Add --labwc-config DIR if that was used when applying.
```

Revert restores original owned font values and removes unchanged generated assets,
exposing the installed fallback. Externally modified outputs remain in place with
conflict diagnostics. It also reverts the other outputs owned by this CLI. Theme
selection is never changed automatically; to disable HoloNight completely, change
the XML theme name after reverting. Restore your override backup manually if needed.

If a conflict prevents recovery, back up the affected file, compare it with the
`last` / `original` values in state or the recovery journal, and resolve the mismatch
before retrying. Do not discard ownership state to force adoption of existing assets.

## Verification

CTest includes semantic consumers, CLI regressions, labwc ownership/projection and
recovery checks, concurrent applies, and staged install/manifest uninstall checks
for `/usr`, user prefixes, and `DESTDIR`. Protocol statuses and modes are checked
against the Settings client's accepted sets.

Optional visual smoke tests require labwc **0.20.2**, GTK3 GI bindings, `grim`, and
`wlr-randr`, plus permission to create an isolated Wayland socket:

```sh
python3 tests/labwc_smoke.py build/test/holonight-appearance-adapter /tmp/labwc-review
```

The harness uses a headless pixman compositor, disposable XDG directories, two GTK
windows with server-side decorations, and a virtual pointer scoped to that compositor.
It captures active/inactive titles, long-title truncation, hover, maximize/restore, shade, native window menus and workspace submenus with long names, live scheme/accent
reload, sticky workspace indicators, right-edge submenu placement, and 1×/2× output rendering. Review the PNGs and compositor log; this is not
part of the default CTest suite. Screenshots from the initial implementation were
reviewed on labwc 0.20.2 / wlroots 0.20.2 / Qt 6.11.2.

Managed HoloNight sessions expose their persistent selected directory through
`HOLONIGHT_LABWC_CONFIG_DIR`; explicit `--labwc-config` takes precedence. Settings
needs no additional arguments. Native rc.xml, menu and theme changes remain visible
on `labwc --reconfigure`, including atomic replacements. Changing the selected
entrypoint requires a new login. Existing ownership of another directory produces
normal conflict guidance; revert against the original directory before switching.
With the packaged configuration, the managed session selects HoloNight and
generates colors and button artwork before starting labwc. The adapter uses
the launcher-provided `HOLONIGHT_LABWC_PACKAGED_CONFIG_DIR` to recognize the
packaged configuration. Fonts use the packaged defaults, and Reapply does not
write a packaged `themerc-override`. Create `~/.config/labwc/rc.xml` with
`<theme><name>HoloNight</name></theme>` and log in again to enable font
synchronization. Copy the packaged config first if you want its bindings.

Snapping region and edge overlays use the semantic `subtle_selection` background
(including its alpha) and `accent` border. Classic and thumbnail switchers use the same
selected colors. The adapter does not set overlay enablement keys; compositor defaults
and user enablement settings continue to apply. These generated colors participate in
the existing ownership, regeneration, override detection and conservative revert rules.

All native labwc menus share this styling, including the complete stock window menu
and workspace submenus. Menus use a 1 px border, 244–360 px width, 12 px horizontal /
6 px vertical item padding, and 1 px separators with 8 px horizontal / 5 px vertical
padding. Submenu offsets remain zero. Colors follow the semantic scheme and accent.
Labwc retains its panel, highlight and submenu shapes; these differ from QML menus.
The custom taskbar menu keeps its four supported actions: stock labwc's current
protocol cannot expose the complete native window menu through that custom menu.
No compositor patches, menu contents or shell bindings are changed.

## Recovering a font ownership conflict

A conflict skips the whole labwc update, preserving both generated assets and rc.xml. The diagnostic identifies the XML field, target path, recorded last-written value and current value. Settings shows it in the save result and Integrations. A new desired font is not itself a conflict.

For the observed `ActiveWindow/size` mismatch, ownership records `13` while rc.xml contains `12`; the historical writer is unknown. Back up the labwc configuration and ownership state before editing. In the reported rc.xml target, reconcile only `<font place="ActiveWindow"><size>` to the recorded `13`, keeping unrelated XML unchanged. Review the backup/diff, then use Settings → Integrations → Reapply appearance (or the adapter apply command). The current configured family/size and colors will then be generated, with the existing point-to-pixel conversion. Do not delete ownership state or adopt modified files silently. No host reconciliation is performed automatically.

When generated assets update but a live compositor reload is unavailable, the result reports that explicitly. Review the update, then use `systemctl --user reload wayland-wm@labwc.service` in a managed labwc session or `labwc --reconfigure` in a standalone session.

## Native titlebar layout

The protocol v1 capability `labwc-titlebar` covers two independent operations.
Both use the adapter lock and the single effective `rc.xml` in
`HOLONIGHT_LABWC_CONFIG_DIR` or the XDG lookup path. Neither requires a
selected theme or appearance file. A missing layout reads as
`icon:iconify,max,close`. Packaged and system configurations are read-only.

```sh
holonight-appearance-adapter labwc-titlebar-get --json
holonight-appearance-adapter labwc-titlebar-set --json \
  --expected-path "$path" --expected-layout "$layout" --layout ':shade,iconify,max,close'
```

Use the returned `titlebar.path` and `titlebar.layout` as the expectations
and check `titlebar.editable` before editing. The sides are separated by a
colon. Each may be empty. Each of `icon,menu,shade,iconify,max,close,desk`
can occur once in total. An unexpected path or competing layout returns
`labwc/titlebar` conflict with the current snapshot. Matching layouts at
the same path succeed without writing or reloading.

The setter edits the latest DOM and commits atomically. XML formatting may
change. A separate `labwc/reload` unavailable outcome leaves the saved file
intact. Layout never enters the appearance ownership journal. External
writers that ignore the adapter lock can still race the final replacement.
Merged and arbitrary command-line configuration files are outside this contract.
