# Managed libinput profiles

Start each render from personal labwc XML. For each pointer record clone
the last matching named device, otherwise the last matching touchpad or
non-touch profile, otherwise the default. Retain unedited attributes and
children and write the named device into private XML. Refuse per-device
scroll speed when the legacy mouse scrollFactor would override it.

The labwc-pointer capability uses the existing validated render and reload
transaction. The CLI tests check profile precedence, conflicts and source
preservation. The isolated compositor probe checks live apply and reset.
