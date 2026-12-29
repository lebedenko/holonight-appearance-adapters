#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
"""Sparse appearance compatibility and deterministic external-edit isolation."""
import json
import os
from desktop_environment import isolated
from pathlib import Path
import subprocess
import sys
import tempfile

adapter, interposer, kconfig = sys.argv[1:]
kconfig = kconfig == "ON"
with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    appearance = root / 'appearance.toml'
    env = isolated(root)

    def run(operation='apply', success=True, environment=None):
        result = subprocess.run([adapter, operation, '--appearance', str(appearance), '--json'],
                                env=environment or env, capture_output=True, text=True)
        if environment and environment.get("CA_TEST_STATE_PATH"):
            if environment.get("CA_TEST_RETARGET"):
                assert appearance.resolve() == Path(environment["CA_TEST_RETARGET"]), "retarget hook did not execute"
            else:
                assert "# external writer" in appearance.read_text(), "mutation hook did not execute"
        assert (result.returncode == 0) == success, result.stdout + result.stderr
        return json.loads(result.stdout)

    labwc = root / 'config/labwc'
    labwc.mkdir(parents=True)
    (labwc / 'rc.xml').write_text('<labwc_config><theme><name>HoloNight</name></theme></labwc_config>')
    original = "# sparse v2\nversion=2\nfuture='preserved'\n[theme]\nscheme='holonight-light'\n"
    appearance.write_text(original)
    result = run()
    if not kconfig:
        assert any(item['status'] == 'unavailable' and 'kde' in item['name'] for item in result['outputs'])
        assert not (root / 'config/kdeglobals').exists()
    assert appearance.read_text() == original
    if kconfig:
        assert 'ColorScheme=holonight-light' in (root / 'config/kdeglobals').read_text()
    # Removing the explicit override applies the default without recreating it.
    appearance.write_text("# reset\nversion=2\n")
    run()
    assert appearance.read_text() == "# reset\nversion=2\n"
    if kconfig:
        assert 'ColorScheme=holonight-dark' in (root / 'config/kdeglobals').read_text()
    before = (root / 'config/gtk-3.0/settings.ini').read_bytes()
    for invalid in ["version=9\n", "version=2\n[typography]\nui_size=1\n"]:
        appearance.write_text(invalid)
        run(success=False)
        assert appearance.read_text() == invalid
        assert (root / 'config/gtk-3.0/settings.ini').read_bytes() == before
    state = root / 'state/holonight/appearance-adapters.json'
    old_state = state.read_bytes()
    theme = root / 'data/themes/HoloNight/labwc/themerc'
    old_theme = theme.read_bytes()
    old_xml = (labwc / 'rc.xml').read_bytes()
    # Exercise changes both before state publication and immediately after it.
    for trigger in [root / 'config/gtk-3.0/settings.ini', state]:
        appearance.write_text("version=2\n[theme]\nscheme='holonight-storm'\n[typography]\nui_size=18\n")
        response = run(success=False, environment=dict(env, LD_PRELOAD=interposer,
                       CA_TEST_STATE_PATH=str(trigger), CA_TEST_APPEARANCE_PATH=str(appearance)))
        assert any(item['name'] == 'canonical' and item['status'] == 'error' for item in response['outputs'])
        assert '# external writer' in appearance.read_text()
        assert state.read_bytes() == old_state
        assert theme.read_bytes() == old_theme
        assert (labwc / 'rc.xml').read_bytes() == old_xml
        assert (root / 'config/gtk-3.0/settings.ini').read_bytes() == before
    # Identical bytes at a different symlink target still invalidate this apply.
    first = root / 'first.toml'
    second = root / 'second.toml'
    first.write_text("version=2\n[theme]\nscheme='holonight-storm'\n[typography]\nui_size=18\n")
    second.write_bytes(first.read_bytes())
    appearance.unlink()
    appearance.symlink_to(first)
    response = run(success=False, environment=dict(env, LD_PRELOAD=interposer,
                   CA_TEST_STATE_PATH=str(state), CA_TEST_APPEARANCE_PATH=str(appearance),
                   CA_TEST_RETARGET=str(second)))
    assert appearance.resolve() == second
    assert second.read_bytes() == first.read_bytes()
    assert state.read_bytes() == old_state
    assert theme.read_bytes() == old_theme
    assert (labwc / 'rc.xml').read_bytes() == old_xml
    assert (root / 'config/gtk-3.0/settings.ini').read_bytes() == before

    # GSettings presence is separate from the effective string, including explicit defaults.
    run('revert')
    schema = 'org.gnome.desktop.interface'
    def setting(*args):
        return subprocess.check_output(['gsettings', args[0], schema, *args[1:]], env=env, text=True).strip()

    quoted = "O'Brien \\ \"Snow\" ☃"
    setting('set', 'icon-theme', json.dumps(quoted, ensure_ascii=False))
    default = setting('get', 'cursor-theme')
    setting('set', 'cursor-theme', default)
    run()
    run()
    owned = json.loads(state.read_text())
    entries = owned['entries']
    assert entries[schema + '/icon-theme']['original'] == quoted
    assert entries[schema + '/cursor-theme']['original_user_set']
    assert not entries[schema + '/font-name']['original_user_set']
    del entries[schema + '/icon-theme']['original_user_set']
    state.write_text(json.dumps(owned))
    run('revert')
    assert json.loads(setting('get', 'icon-theme')) == quoted
    keyfile = (root / 'config/glib-2.0/settings/keyfile').read_text()
    assert 'cursor-theme=' in keyfile and 'font-name=' not in keyfile

    run()
    gtk = root / 'config/gtk-4.0/settings.ini'
    saved = gtk.read_bytes()
    gtk.unlink()
    gtk.mkdir()
    run(success=False)
    run('revert', success=False)
    retained = json.loads(state.read_text())['entries']
    assert retained and all(key.startswith('gtk4/') for key in retained)
    gtk.rmdir()
    gtk.write_bytes(saved)
    run('revert')
    assert not json.loads(state.read_text())['entries']
    state.write_text(json.dumps({'entries': {'bad': {'kind': 'unknown', 'target': 'x', 'last': 'y'}}}))
    run('revert', success=False)
    assert 'bad' in json.loads(state.read_text())['entries']
    if not kconfig:
        state.write_text(json.dumps({'entries': {'kde/General/font': {
            'kind': 'kde', 'target': str(root / 'config/kdeglobals'), 'key': 'General/font',
            'original': None, 'last': 'managed'}}}))
        assert run('revert')['degraded']
        assert 'kde/General/font' in json.loads(state.read_text())['entries']

    state.write_text('{"entries":{}}')
    run()
    published = state.read_bytes()
    saved = gtk.read_bytes()
    failure = dict(env, LD_PRELOAD=interposer, CA_TEST_FAIL_RENAME=str(state))
    result = run('revert', success=False, environment=failure)
    assert any(item['name'] == 'state' for item in result['outputs'])
    assert state.read_bytes() == published
    assert sorted(gtk.read_bytes().split()) == sorted(saved.split())
    run('revert')
    result = run(success=False, environment=dict(env, LD_PRELOAD=interposer, CA_TEST_STATE_PATH=str(state),
                 CA_TEST_APPEARANCE_PATH=str(appearance), CA_TEST_BLOCK_ROLLBACK=str(gtk)))
    failures = [item for item in result['outputs'] if item['name'].startswith('rollback/')]
    retained = json.loads(state.read_text())['entries']
    assert len(failures) == len(retained) == 4
    gtk.rmdir()
    gtk.with_suffix('.ini.saved').rename(gtk)
    run('revert')
    assert not json.loads(state.read_text())['entries']

    unusual = root / 'gtk-3.0-parent'
    alternate = dict(env, XDG_CONFIG_HOME=str(unusual))
    unusual_gtk = unusual / 'gtk-4.0/settings.ini'
    unusual_gtk.parent.mkdir(parents=True)
    content = '# keep\n[Settings]\nother=keep\n[Extra]\nx=y\n'
    unusual_gtk.write_text(content)
    unusual_gtk.chmod(0o640)
    renames = root / "renames"
    alternate.update(LD_PRELOAD=interposer, CA_TEST_RENAMES=str(renames))
    run(environment=alternate)
    assert renames.read_text().splitlines().count(str(unusual_gtk)) == 1
    assert unusual_gtk.stat().st_mode & 0o777 == 0o640
    assert json.loads(state.read_text())['entries']['gtk4/gtk-font-name']['target'] == str(unusual_gtk)
    stamp = unusual_gtk.stat().st_mtime_ns
    run(environment=alternate)
    assert unusual_gtk.stat().st_mtime_ns == stamp
    run('revert', environment=alternate)
    assert unusual_gtk.read_text() == content
    run(success=False, environment=dict(alternate, CA_TEST_EDIT_GTK=str(unusual_gtk)))
    assert '# concurrent edit' in unusual_gtk.read_text()
    assert 'gtk-font-name' not in unusual_gtk.read_text()

    if kconfig:
        kde = unusual / 'kdeglobals'
        immutable = '[General]\nColorScheme[$i]=External\n'
        kde.write_text(immutable)
        run(success=False, environment=alternate)
        assert kde.read_text() == immutable
        kde.write_text('[General]\nother=keep\n')
        renames.write_text('')
        run(environment=alternate)
        assert renames.read_text().splitlines().count(str(kde)) == 1
        stamp = kde.stat().st_mtime_ns
        run(environment=alternate)
        assert kde.stat().st_mtime_ns == stamp
        run('revert', environment=alternate)
        assert 'other=keep' in kde.read_text()

    syncs = root / 'syncs'
    counted = dict(env, LD_PRELOAD=interposer, CA_TEST_SYNC=str(syncs))
    run(environment=counted)
    run(environment=counted)
    assert syncs.read_text().splitlines() == ['sync']
    run('revert', environment=counted)
    assert syncs.read_text().splitlines() == ['sync', 'sync']
    replacement = subprocess.run([adapter, 'apply', '--appearance', str(appearance), '--policy', 'replace', '--json'],
                                 env=env, capture_output=True, text=True, check=True)
    backup = Path(json.loads(replacement.stdout)['backup_location'])
    assert json.loads((backup / 'gsettings.json').read_text())[schema + '/icon-theme'] == quoted
    presence = json.loads((backup / 'gsettings-presence.json').read_text())
    assert presence[schema + '/icon-theme'] and not presence[schema + '/font-name']

    # A second replacement still takes a backup, without staging unchanged assets.
    assets = theme.parent
    identity = assets.stat().st_ino, theme.stat().st_mtime_ns
    renames.write_text('')
    traced = dict(env, LD_PRELOAD=interposer, CA_TEST_RENAMES=str(renames))
    stamp = state.stat().st_mtime_ns
    run(environment=traced)
    assert state.stat().st_mtime_ns == stamp and not renames.read_text()
    replacement = subprocess.run([adapter, 'apply', '--appearance', str(appearance), '--policy', 'replace', '--json'],
                                 env=traced, capture_output=True, text=True, check=True)
    second_backup = Path(json.loads(replacement.stdout)['backup_location'])
    assert second_backup != backup and (second_backup / 'manifest.json').is_file()
    assert '.holonight-stage-' not in renames.read_text()
    assert identity == (assets.stat().st_ino, theme.stat().st_mtime_ns)

    # A missing schema is retryable even on machines with all production schemas installed.
    unavailable = 'org.example.not-installed/key'
    owned = json.loads(state.read_text())
    owned['entries'][unavailable] = dict(kind='gsettings', target=unavailable, last='managed', original='old')
    state.write_text(json.dumps(owned))
    result = run('revert')
    assert result['degraded'] and all(item['status'] != 'error' for item in result['outputs'])
    assert list(json.loads(state.read_text())['entries']) == [unavailable]

    run()
    keyfile_path = root / 'config/glib-2.0/settings/keyfile'
    valid = keyfile_path.read_bytes()
    keyfile_path.write_text('[broken')
    run(success=False)
    run('revert', success=False)
    assert keyfile_path.read_text() == '[broken'
    assert schema + '/font-name' in json.loads(state.read_text())['entries']
    keyfile_path.write_bytes(valid)
    run('revert')
    assert list(json.loads(state.read_text())['entries']) == [unavailable]
