# Reliable desktop appearance updates

The CLI holds the component state lock while recovering, reading ownership,
applying changes and publishing state. Protocol v1 and theme projections stay
stable. Options belong to one invocation. The protocol module encodes outputs,
state owns JSON compatibility and replacement backups, and the transaction
module coordinates the GTK, KDE, GSettings and labwc implementations.

## Ownership and failure boundaries

An absent key is a successful read. A different value or deletion is preserved
unless replacement was requested. Replacement captures a new baseline for
changed values and writes a durable backup even for a no-op. Unknown kinds
are errors. Legacy null entries are ignored. GSettings stores the effective
string and an additive original_user_set flag. Missing flags imply explicit
values because historical inheritance is unknowable. Backups keep the existing
string map and a separate presence map.

Unavailable backends retain ownership for retry. Apply aborts on read, parse
or write failures. Revert processes independent outputs and commits only
remaining ownership. State publication failure unwinds completed mutations
in reverse order. Each unsuccessful restoration produces a protocol diagnostic.
Retain retry information where state storage permits. The canonical revision
and resolved path must still match after publication and reload.

Only labwc has durable interrupted-update recovery. Journal the preimages
and intended ownership before mutation. Publish changed assets by sibling
directory rename. Font and override edits need the journal even when assets
are unchanged. Preserve external edits and retain evidence on recovery or
cleanup failure. Other backends use in-process undo, so process termination
can leave partial changes.

## Acceptance

Run isolated native and container tests with and without KConfig. Exercise
external edits, missing and inaccessible keys, inherited and quoted strings,
failed publication, rollback, cleanup and retry. Compare isolated file traces
for initial apply, repeat, replacement, status and revert. Each changed GTK
document commits once, KDE and GSettings synchronize by batch, and a repeated
preserve operation skips state publication, staging and compositor reload.
Timings are descriptive only.
