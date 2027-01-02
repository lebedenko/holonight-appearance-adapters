#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
"""Isolated CLI ownership, projection, failure and concurrency tests."""
import concurrent.futures
import json
import os
from desktop_environment import isolated
from pathlib import Path
import subprocess
import shutil
import select
import sys
import tempfile
import xml.etree.ElementTree as ET

adapter = sys.argv[1]
with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    env = dict(isolated(root), HOLONIGHT_LABWC_CONFIG_DIR=str(root / "custom"))
    tools = root / 'bin'
    tools.mkdir()
    systemctl = tools / 'systemctl'
    reload_log = root / 'reload.log'
    systemctl.write_text('''#!/bin/sh
case "$*" in
  "--user show -p ActiveState -p MainPID wayland-wm@labwc.service")
    printf 'ActiveState=%s\nMainPID=%s\n' "${TEST_ACTIVE:-inactive}" "${TEST_MAIN_PID:-0}" ;;
  "--user reload wayland-wm@labwc.service")
    printf 'reload\n' >> "$TEST_RELOAD_LOG"
    if [ -n "$TEST_EDIT" ]; then
      if [ -n "$TEST_ASSET" ]; then echo external > "$TEST_ASSET"; fi
      test -f "$TEST_JOURNAL" && echo '# external' >> "$TEST_EDIT"
    fi
    exit "${TEST_RELOAD_STATUS:-0}" ;;
  *) exit 99 ;;
esac
''')
    systemctl.chmod(0o755)
    env['PATH'] = str(tools) + os.pathsep + env['PATH']
    appearance = root / 'appearance.toml'
    fixture = (Path(__file__).with_name('adapter_cli_tests.sh').read_text().split("<<'EOF'\n", 1)[1].split('\nEOF', 1)[0])
    appearance.write_text(fixture)
    config = root / 'custom'
    config.mkdir()
    rc = config / 'rc.xml'
    original = '<labwc_config><!--keep--><theme><name>HoloNight</name><font place="ActiveWindow"><name>Old</name><size>9</size><weight>bold</weight><slant>italic</slant></font><font place="MenuItem"><name>Menu</name><weight>bold</weight><slant>italic</slant></font></theme><keyboard/><snapping><overlay><enabled>no</enabled></overlay></snapping></labwc_config>'
    rc.write_text(original)
    theme = root / 'data/themes/HoloNight/labwc'

    def run(operation='apply', extra=(), check=True, environment=None):
        result = subprocess.run([adapter, operation, '--appearance', str(appearance), '--json', *extra], env=environment or env, capture_output=True, text=True)
        assert (result.returncode == 0) == check, result.stderr + result.stdout
        value = json.loads(result.stdout)
        assert value['protocol_version'] == 1
        assert all(x['status'] in {'applied', 'unchanged', 'restored', 'unavailable', 'delegated', 'application-owned', 'conflict', 'error'} and x['apply_mode'] in {'live', 'relaunch', 'delegated', 'session-restart'} for x in value['outputs'])
        return {x['name']: x for x in value['outputs']}

    packaged = root / 'packaged'
    packaged.mkdir()
    packaged_rc = packaged / 'rc.xml'
    packaged_rc.write_text('<labwc_config><theme><name>HoloNight</name></theme></labwc_config>')
    packaged_rc.chmod(0o444)
    packaged.chmod(0o555)
    packaged_env = dict(env, HOLONIGHT_LABWC_CONFIG_DIR=str(packaged),
                        HOLONIGHT_LABWC_PACKAGED_CONFIG_DIR=str(packaged),
                        XDG_DATA_HOME=str(root / 'packaged-data'), XDG_STATE_HOME=str(root / 'packaged-state'))
    packaged_theme = root / 'packaged-data/themes/HoloNight/labwc'
    packaged_bytes = packaged_rc.read_bytes()
    def titlebar(desired=None, expected='icon:iconify,max,close', environment=env, target=rc, ok=True):
        args = ['labwc-titlebar-get'] if desired is None else [
            'labwc-titlebar-set', '--expected-path', str(target), '--expected-layout', expected, '--layout', desired]
        result = subprocess.run([adapter, *args, '--json'], env=environment, capture_output=True, text=True)
        assert (result.returncode == 0) == ok, result.stdout
        return json.loads(result.stdout)

    system_rc = root / 'title-system/labwc/rc.xml'
    system_rc.parent.mkdir(parents=True)
    system_rc.write_text(original)
    system_env = dict(env, HOLONIGHT_LABWC_CONFIG_DIR='', XDG_CONFIG_DIRS=str(root / 'title-system'))
    assert not titlebar(environment=system_env)['titlebar']['editable']
    titlebar(':', environment=system_env, target=system_rc, ok=False)
    assert system_rc.read_text() == original
    system_rc.rename(root / 'unused-system.xml')
    assert not titlebar(environment=packaged_env)['titlebar']['editable']
    titlebar(':', environment=packaged_env, target=packaged_rc, ok=False)
    assert titlebar()['titlebar'] == dict(layout='icon:iconify,max,close', path=str(rc), editable=True)
    assert rc.read_text() == original
    full = 'icon,menu,desk:shade,iconify,max,close'
    rc.write_text(original.replace('<name>HoloNight</name>', '<name>Other</name>'))
    assert titlebar(full)['outputs'][1]['status'] == 'unavailable'
    assert ET.parse(rc).findtext('theme/name') == 'Other'
    rc.write_text(rc.read_text().replace('<name>Other</name>', '<name>HoloNight</name>'))
    assert titlebar()['titlebar']['layout'] == full
    assert len(titlebar(full)['outputs']) == 1
    assert titlebar(':')['outputs'][0]['status'] == 'conflict'
    assert titlebar(':', full, target=packaged_rc)['outputs'][0]['status'] == 'conflict'
    assert '<!--keep-->' in rc.read_text() and ET.parse(rc).find('keyboard') is not None
    assert ET.parse(rc).findtext('theme/font/name') == 'Old'
    assert not (root / 'state/holonight/appearance-adapters.json').exists()
    run()
    run('revert')
    assert titlebar()['titlebar']['layout'] == full
    for bad in ('close:close', 'bogus:', '::', 'icon,:'):
        titlebar(bad, full, ok=False)
    for bad in ('<invalid', '<theme/><theme/>', '<theme><titlebar><layout>:bad</layout></titlebar></theme>'):
        raw = f'<labwc_config>{bad}</labwc_config>'
        rc.write_text(raw)
        titlebar(':', ok=False)
        assert rc.read_text() == raw
    rc.write_text('<labwc_config/>')
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        results = list(pool.map(titlebar, [':', 'close:']))
    assert sorted(r['outputs'][0]['status'] for r in results) == ['applied', 'conflict']
    assert ET.parse(rc).findtext('theme/titlebar/layout') in (':', 'close:')
    rc.write_text(original)
    try:
        assert run(environment=packaged_env)['labwc/theme']['status'] == 'applied'
        dark = (packaged_theme / 'themerc').read_bytes()
        dark_button = (packaged_theme / 'close-active.svg').read_bytes()
        assert len(list(packaged_theme.glob('*.svg'))) == 36
        assert run(environment=packaged_env)['labwc/theme']['status'] == 'unchanged'
        appearance.write_text(fixture.replace('holonight-dark', 'holonight-light').replace('accent = "blue"', 'accent = "violet"'))
        assert run(extra=('--policy', 'replace'), environment=packaged_env)['labwc/theme']['status'] == 'applied'
        assert (packaged_theme / 'themerc').read_bytes() != dark
        assert (packaged_theme / 'close-active.svg').read_bytes() != dark_button
        assert all(not name.startswith('labwc/font/') for name in run('status', environment=packaged_env))
        assert packaged_rc.read_bytes() == packaged_bytes
        assert sorted(p.name for p in packaged.iterdir()) == ['rc.xml']
        assert not (root / 'config/labwc/rc.xml').exists()
        run('revert', environment=packaged_env)
        assert not (packaged_theme / 'themerc').exists()
        run(environment=packaged_env)
        personal_env = dict(packaged_env, HOLONIGHT_LABWC_CONFIG_DIR=str(config))
        rc.write_text(original.replace('<name>HoloNight</name>', '<name>Other</name>', 1))
        assert run(environment=personal_env)['labwc/selection']['status'] == 'delegated'
        rc.write_text(original)
        run(environment=packaged_env, extra=('--labwc-config', str(config)))
        assert ET.fromstring(rc.read_text()).find('./theme/font[@place="ActiveWindow"]/size').text == '16'
        run('revert', environment=personal_env)
    finally:
        packaged.chmod(0o755)
    rc.write_text(original)
    appearance.write_text(fixture)

    menu = config / 'menu.xml'
    menu.write_text('<openbox_menu/>')
    result = run()
    assert result['labwc/theme']['status'] == 'applied'
    assert result['labwc/reload']['status'] == 'unavailable'
    assert len(list(theme.glob('*.svg'))) == 36
    for svg in theme.glob('*.svg'):
        element = ET.fromstring(svg.read_text())
        assert element.attrib['width'] == '30'
        assert 'currentColor' not in svg.read_text()
    doc = ET.fromstring(rc.read_text())
    assert doc.find('./snapping/overlay/enabled').text == 'no'
    assert doc.find('./theme/font[@place="ActiveWindow"]/size').text == '16'
    assert doc.find('./theme/font[@place="ActiveWindow"]/name').text == 'Inter'
    assert doc.find('./theme/font[@place="ActiveWindow"]/weight').text == 'bold'
    assert doc.find('./theme/font[@place="ActiveWindow"]/slant').text == 'italic'
    for place in ['ActiveWindow', 'InactiveWindow', 'MenuItem', 'MenuHeader']:
        assert doc.find(f'./theme/font[@place="{place}"]/name').text == 'Inter'
        assert doc.find(f'./theme/font[@place="{place}"]/size').text == '16'
    assert doc.find('./theme/font[@place="InactiveWindow"]/weight') is None
    assert doc.find('./theme/font[@place="InactiveWindow"]/slant') is None
    assert doc.find('./theme/font[@place="MenuItem"]/weight').text == 'bold'
    assert doc.find('./theme/font[@place="MenuItem"]/slant').text == 'italic'
    assert '<!--keep-->' in rc.read_text()
    first = (theme / 'themerc').read_bytes()
    themed_keys = [f'snapping.overlay.{kind}.{role}.color'
                   for kind in ('region', 'edge') for role in ('bg', 'border')]
    themed_keys += [f'osd.window-switcher.style-thumbnail.item.active.{role}.color'
                    for role in ('bg', 'border')]
    def colors(data):
        return dict(line.split(': ', 1) for line in data.decode().splitlines() if ': ' in line)
    assert all(key in colors(first) for key in themed_keys)
    assert not any('.enabled:' in line for line in first.decode().splitlines())
    assert menu.read_text() == '<openbox_menu/>'
    applied_xml = rc.read_bytes()
    assert run()['labwc/theme']['status'] == 'unchanged'
    assert rc.read_bytes() == applied_xml
    assert run('status')['labwc/file/themerc']['status'] == 'applied'
    assert run('status', environment=dict(env, XDG_DATA_HOME=str(root / 'different-data')))['labwc/file/themerc']['status'] == 'conflict'
    appearance.write_text(fixture.replace('title_family = "Audiowide"', 'title_family = "Rajdhani"').replace('title_size = 10', 'title_size = 24'))
    assert run()['labwc/theme']['status'] == 'unchanged'
    assert run('status')['labwc/font/ActiveWindow/name']['status'] == 'applied'
    appearance.write_text(fixture.replace('holonight-dark', 'holonight-light').replace('accent = "blue"', 'accent = "violet"').replace('ui_size = 12', 'ui_size = 18').replace('ui_family = "Inter"', 'ui_family = "DejaVu Sans"'))
    assert run('status')['labwc/file/themerc']['status'] == 'conflict'
    run()
    regenerated = (theme / 'themerc').read_bytes()
    assert all(colors(regenerated)[key] != colors(first)[key] for key in themed_keys)
    doc = ET.fromstring(rc.read_text())
    for place in ['ActiveWindow', 'InactiveWindow', 'MenuItem', 'MenuHeader']:
        assert doc.find(f'./theme/font[@place="{place}"]/name').text == 'DejaVu Sans'
        assert doc.find(f'./theme/font[@place="{place}"]/size').text == '24'
    override = config / 'themerc-override'
    enablement = 'snapping.overlay.*.bg.enabled: no\nsnapping.overlay.*.border.enabled: yes\n'
    override.write_text(enablement)
    assert 'labwc/overrides' not in run()
    assert override.read_text() == enablement
    for key in themed_keys:
        override.write_text(f'{key}: #12345678\n')
        assert run()['labwc/overrides']['status'] == 'conflict'
        assert run('status')['labwc/overrides']['status'] == 'conflict'
        assert override.read_text() == f'{key}: #12345678\n'
    override.write_text('window.*.title.bg.color: #123456\nborder.width: 4\n')
    assert run()['labwc/overrides']['status'] == 'conflict'
    assert run('status')['labwc/overrides']['status'] == 'conflict'
    assert '#123456' in override.read_text()
    rc.write_text(rc.read_text().replace('HoloNight', 'Other'))
    appearance.write_text(fixture)
    assert run()['labwc/selection']['status'] == 'delegated'
    assert (theme / 'themerc').read_bytes() != first
    rc.write_text(rc.read_text().replace('Other', 'HoloNight'))
    run()
    (theme / 'close-active.svg').write_text('external')
    assert run()['labwc/file/close-active.svg']['status'] == 'conflict'
    assert run('revert')['labwc/file/close-active.svg']['status'] == 'unchanged'
    assert (theme / 'close-active.svg').read_text() == 'external'
    assert not (theme / 'themerc').exists()
    assert ET.fromstring(rc.read_text()).find('./theme/font[@place="ActiveWindow"]/name').text == 'Old'
    restored = ET.fromstring(rc.read_text())
    assert restored.find('./theme/font[@place="MenuItem"]/name').text == 'Menu'
    assert restored.find('./theme/font[@place="MenuItem"]/size') is None
    assert restored.find('./theme/font[@place="MenuHeader"]') is None
    assert restored.find('./theme/font[@place="InactiveWindow"]') is None
    # Restore the owned bytes, then complete revert and apply concurrently.
    state = json.loads((root / 'state/holonight/appearance-adapters.json').read_text())
    assert 'labwc/file/close-active.svg' not in state['entries']
    (theme / 'close-active.svg').unlink()
    run('revert')
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as executor:
        results = list(executor.map(lambda _: run(), range(4)))
    assert sum(x['labwc/theme']['status'] == 'applied' for x in results) == 1
    # Successive font changes compare current output to the last write, not the new request.
    asset_inode = theme.stat().st_ino
    for family, points, pixels in [('DejaVu Sans', 14, '19'), ('Inter', 12, '16')]:
        appearance.write_text(fixture.replace('ui_size = 12', f'ui_size = {points}').replace('ui_family = "Inter"', f'ui_family = "{family}"'))
        assert run()['labwc/theme']['status'] == 'applied'
        assert theme.stat().st_ino == asset_inode
        doc = ET.fromstring(rc.read_text())
        assert doc.find('./theme/font[@place="ActiveWindow"]/name').text == family
        assert doc.find('./theme/font[@place="ActiveWindow"]/size').text == pixels
    # External menu font edits block apply and survive revert.
    edited = ET.fromstring(rc.read_text())
    edited.find('./theme/font[@place="MenuItem"]/size').text = '31'
    rc.write_text(ET.tostring(edited, encoding='unicode'))
    appearance.write_text(fixture.replace('holonight-dark', 'holonight-mocha').replace('accent = "blue"', 'accent = "violet"'))
    before_files = {p.name: p.read_bytes() for p in theme.iterdir()}
    before_xml = rc.read_bytes()
    conflict = run()['labwc/font/MenuItem/size']
    assert conflict['status'] == 'conflict'
    assert 'custom font preserved' in conflict['diagnostic']
    assert ET.fromstring(rc.read_text()).find('./theme/font[@place="MenuItem"]/size').text == '31'
    assert {p.name: p.read_bytes() for p in theme.iterdir()} != before_files
    appearance.write_text(fixture)
    assert run('revert')['labwc/font/MenuItem/size']['status'] == 'unchanged'
    assert ET.fromstring(rc.read_text()).find('./theme/font[@place="MenuItem"]/size').text == '31'
    edited = ET.fromstring(rc.read_text())
    edited.find('./theme/font[@place="MenuItem"]/size').text = '16'
    rc.write_text(ET.tostring(edited, encoding='unicode'))
    run('revert')
    run()
    # Reconciled output applies the latest colors and reloads exactly once.
    with subprocess.Popen([sys.argv[2]], stdout=subprocess.PIPE, text=True) as compositor:
        try:
            assert compositor.stdout.readline().strip() == 'ready'
            probe_env = dict(env, LABWC_PID=str(compositor.pid))
            assert titlebar(':shade,close', environment=probe_env)['result'] == 'success'
            assert select.select([compositor.stdout], [], [], 2)[0]
            assert compositor.stdout.readline().strip() == 'reload'
            titlebar(':shade,close', environment=probe_env)
            assert not select.select([compositor.stdout], [], [], 0.1)[0]
            live_env = dict(env, LABWC_PID=str(compositor.pid), TEST_ACTIVE='active', TEST_MAIN_PID='1')
            appearance.write_text(fixture.replace('holonight-dark', 'holonight-mocha').replace('accent = "blue"', 'accent = "violet"'))
            result = run(environment=live_env)
            assert result['labwc/theme']['status'] == 'applied'
            assert 'labwc/reload' not in result
            assert select.select([compositor.stdout], [], [], 2)[0]
            assert compositor.stdout.readline().strip() == 'reload'
            assert run(environment=live_env)['labwc/theme']['status'] == 'unchanged'
            assert not select.select([compositor.stdout], [], [], 0.1)[0]
            assert (theme / 'themerc').read_bytes() != first
        finally:
            compositor.terminate()
            compositor.wait(timeout=5)
    appearance.write_text(fixture)
    run()
    # A managed compositor needs no readable executable link. PID matching is mandatory.
    managed = dict(env, HOLONIGHT_SESSION_READY='1', LABWC_PID='1000000000',
                   TEST_ACTIVE='active', TEST_MAIN_PID='1000000000', TEST_RELOAD_LOG=str(reload_log))
    alternate = fixture.replace('holonight-dark', 'holonight-mocha')
    appearance.write_text(alternate)
    assert 'labwc/reload' not in run(environment=managed)
    assert reload_log.read_text() == 'reload\n'
    appearance.write_text(fixture)
    result = run(environment=dict(managed, TEST_MAIN_PID='1000000001'))
    assert 'does not match' in result['labwc/reload']['diagnostic']
    assert reload_log.read_text() == 'reload\n'
    appearance.write_text(alternate)
    assert 'missing or inactive' in run(environment=dict(managed, TEST_ACTIVE='inactive'))['labwc/reload']['diagnostic']
    appearance.write_text(fixture)
    result = run(environment=dict(managed, TEST_RELOAD_STATUS='1'))
    assert result['labwc/theme']['status'] == 'applied'
    assert 'reload failed' in result['labwc/reload']['diagnostic']
    assert reload_log.read_text() == 'reload\nreload\n'
    journal = root / 'state/holonight/appearance-adapters.json.labwc-recovery.json'
    before = (theme / 'themerc').read_bytes()
    appearance.write_text(alternate)
    result = run(check=False, environment=dict(managed, TEST_EDIT=str(appearance), TEST_JOURNAL=str(journal)))
    assert result['canonical']['status'] == 'error' and '# external' in appearance.read_text()
    assert not journal.exists() and (theme / 'themerc').read_bytes() == before
    appearance.write_text(alternate)
    asset = theme / 'themerc'
    result = run(check=False, environment=dict(managed, TEST_EDIT=str(appearance), TEST_JOURNAL=str(journal),
                                               TEST_ASSET=str(asset)))
    assert journal.exists() and asset.read_text().strip() == 'external'
    assert any(name.startswith('rollback/') for name in result)
    assert run('status', check=False)['labwc/recovery']['status'] == 'error'
    asset.write_bytes(before)
    run('status')
    assert not journal.exists()
    appearance.write_text(fixture)
    # A changed title font is preserved and blocks a complete labwc update.
    rc.write_text(rc.read_text().replace('Inter', 'External'))
    assert run()['labwc/font/ActiveWindow/name']['status'] == 'conflict'
    assert run('revert')['labwc/font/ActiveWindow/name']['status'] == 'unchanged'
    assert 'External' in rc.read_text()
    # Malformed XML does not prevent other adapter outputs from working.
    rc.write_text('<broken')
    assert run(check=False)['labwc/selection']['status'] == 'conflict'
    assert rc.read_text() == '<broken'
    # Unowned generated paths are never adopted automatically.
    rc.write_text(original)
    (theme / 'themerc').write_text('unowned')
    assert run()['labwc/file/themerc']['status'] == 'conflict'
    # Failed stage write rolls back GTK/KDE projections too.
    broken = root / 'blocked'
    broken.write_text('file')
    failed_env = dict(env, XDG_DATA_HOME=str(broken), XDG_STATE_HOME=str(root / 'failure-state'))
    before = (root / 'config/gtk-3.0/settings.ini').read_bytes()
    run(check=False, environment=failed_env)
    assert (root / 'config/gtk-3.0/settings.ini').read_bytes() == before
    # A font write failure after theme replacement rolls all owned outputs back.
    locked_config = root / 'font-failure'
    locked_config.mkdir()
    locked_rc = locked_config / 'rc.xml'
    locked_rc.write_text(original)
    locked_config.chmod(0o555)
    font_env = dict(env, XDG_DATA_HOME=str(root / 'font-failure-data'), XDG_STATE_HOME=str(root / 'font-failure-state'))
    try:
        titlebar(':', environment=dict(env, HOLONIGHT_LABWC_CONFIG_DIR=str(locked_config)), target=locked_rc, ok=False)
        result = subprocess.run([adapter, 'apply', '--appearance', str(appearance), '--labwc-config', str(locked_config), '--json'], env=font_env, capture_output=True, text=True)
        assert result.returncode == 1 and 'labwc update failed' in result.stdout and 'rollback/' not in result.stdout
        assert locked_rc.read_text() == original
        assert not (root / 'font-failure-data/themes/HoloNight/labwc/themerc').exists()
        assert (root / 'config/gtk-3.0/settings.ini').read_bytes() == before
    finally:
        locked_config.chmod(0o755)
    # Replay an interrupted update before status; then preserve external edits during recovery.
    recovery_state = root / 'recovery-state/holonight/appearance-adapters.json'
    recovery_state.parent.mkdir(parents=True)
    recovery_state.write_text('{"entries":{}}')
    target = root / 'recovery-file'
    target.write_text('interrupted')
    entry = {'kind': 'labwc-file', 'target': str(target), 'last': 'interrupted', 'original': 'before'}
    journal = Path(str(recovery_state) + '.labwc-recovery.json')
    journal.write_text(json.dumps({'entries': {'labwc/file/test': entry}, 'before': {'labwc/file/test': entry}}))
    recovery_env = dict(env, XDG_STATE_HOME=str(root / 'recovery-state'))
    run('status', environment=recovery_env)
    assert target.read_text() == 'before' and not journal.exists()
    journal.write_text(json.dumps({'entries': {'labwc/file/test': entry}, 'before': {'labwc/file/test': entry}}))
    target.write_text('external')
    assert run('status', check=False, environment=recovery_env)['labwc/recovery']['status'] == 'error'
    assert target.read_text() == 'external' and journal.exists()
    # Interrupted override writes roll back only the tracked block.
    journal.unlink()
    block = '# BEGIN HoloNight appearance\nwindow.active.title.bg.color: #123456\n# END HoloNight appearance\n'
    override.write_text('unrelated: keep\n' + block)
    override_entry = {'kind': 'labwc-override', 'target': str(override), 'last': block, 'original': None}
    journal.write_text(json.dumps({'entries': {'labwc/overrides/appearance': override_entry}, 'before': {'labwc/overrides/appearance': override_entry}}))
    run('status', environment=recovery_env)
    assert override.read_text() == 'unrelated: keep\n' and not journal.exists()
    blocked = root / 'blocked-stage'
    blocked.write_text('external')
    journal.write_text(json.dumps({'stage': str(blocked), 'entries': {}, 'before': {}}))
    assert run('status', check=False, environment=recovery_env)['labwc/recovery']['status'] == 'error'
    assert journal.exists() and blocked.read_text() == 'external'
    blocked.unlink()
    run('status', environment=recovery_env)
    assert not journal.exists()
    # Standard XDG search can select a system rc.xml, without creating user rc.xml.
    system = root / 'system/labwc'
    system.mkdir(parents=True)
    (system / 'rc.xml').write_text('<labwc_config><theme><name>Other</name></theme></labwc_config>')
    result = subprocess.run([adapter, 'status', '--json'], env=dict(env, HOLONIGHT_LABWC_CONFIG_DIR=''), capture_output=True, text=True, check=True)
    assert 'HoloNight is not selected' in result.stdout
    assert not (root / 'config/labwc/rc.xml').exists()
    # Recover the interruption between the two directory renames, preserving unknown files.
    gap_state = root / 'gap-state/holonight/appearance-adapters.json'
    gap_state.parent.mkdir(parents=True)
    gap_state.write_text('{"entries":{}}')
    directory = root / 'gap-theme'
    backup = root / 'gap-backup'
    backup.mkdir()
    (backup / 'themerc').write_text('before')
    (backup / 'unmanaged').write_text('keep')
    gap_entry = {'kind': 'labwc-file', 'target': str(directory / 'themerc'), 'last': 'interrupted', 'original': 'before'}
    gap_journal = Path(str(gap_state) + '.labwc-recovery.json')
    gap_journal.write_text(json.dumps({'entries': {'labwc/file/themerc': gap_entry}, 'before': {'labwc/file/themerc': gap_entry}, 'directory': str(directory), 'backup': str(backup)}))
    run('status', environment=dict(env, XDG_STATE_HOME=str(root / 'gap-state')))
    assert (directory / 'themerc').read_text() == 'before'
    assert (directory / 'unmanaged').read_text() == 'keep'
    assert not gap_journal.exists() and not backup.exists()
    # Unset XDG paths resolve below HOME, while a normal user rc.xml selects the theme.
    home = root / 'home-fallback'
    default_rc = home / '.config/labwc/rc.xml'
    default_rc.parent.mkdir(parents=True)
    default_rc.write_text(original)
    home_env = dict(env, HOME=str(home))
    for key in ['XDG_CONFIG_HOME', 'XDG_DATA_HOME', 'XDG_STATE_HOME', 'HOLONIGHT_LABWC_CONFIG_DIR']:
        home_env.pop(key)
    # A fallback installed under ~/.local is recognized only when its entire payload is unchanged.
    home_theme = home / '.local/share/themes/HoloNight/labwc'
    shutil.copytree(Path(adapter).parent / 'labwc-fallback', home_theme)
    fallback_bytes = (home_theme / 'themerc').read_bytes()
    subprocess.run([adapter, 'apply', '--appearance', str(appearance), '--json'], env=home_env, check=True, capture_output=True)
    assert (home / '.local/share/themes/HoloNight/labwc/themerc').exists()
    subprocess.run([adapter, 'revert', '--json'], env=home_env, check=True, capture_output=True)
    assert (home_theme / 'themerc').read_bytes() == fallback_bytes
    # Explicit replacement recovers stale/deleted fields and assets without changing unrelated XML.
    rc.write_text(original)
    env = dict(env, XDG_DATA_HOME=str(root / 'replacement-data'), XDG_STATE_HOME=str(root / 'replacement-state'))
    theme = root / 'replacement-data/themes/HoloNight/labwc'
    appearance.write_text(fixture)
    run()
    edited = ET.fromstring(rc.read_text())
    active = edited.find('./theme/font[@place="ActiveWindow"]')
    active.remove(active.find('size'))
    rc.write_text(ET.tostring(edited, encoding='unicode'))
    (theme / 'close-active.svg').write_text('manual asset')
    (theme / 'max-active.svg').unlink()
    (theme / 'extra.txt').write_text('keep extra')
    override.write_text('window.*.title.bg.color: #123456\nborder.color: #abcdef\nmenu.items.font: custom\n')
    state_path = root / 'replacement-state/holonight/appearance-adapters.json'
    state = json.loads(state_path.read_text())
    state['entries']['legacy/null'] = None
    state_path.write_text(json.dumps(state))
    run(extra=('--policy', 'replace'))
    assert ET.fromstring(rc.read_text()).find('./theme/font[@place="ActiveWindow"]/size').text == '16'
    assert ET.fromstring(rc.read_text()).find('./theme/font[@place="ActiveWindow"]/weight').text == 'bold'
    assert (theme / 'close-active.svg').read_text() != 'manual asset'
    assert (theme / 'max-active.svg').exists()
    assert (theme / 'extra.txt').read_text() == 'keep extra'
    assert override.read_text().startswith('window.*.title.bg.color: #123456')
    assert override.read_text().count('# BEGIN HoloNight appearance') == 1
    assert 'labwc/overrides' not in run('status')
    state = json.loads(state_path.read_text())
    assert 'legacy/null' not in state['entries']
    assert state['entries']['labwc/font/ActiveWindow/size']['original'] is None
    assert state['entries']['labwc/file/close-active.svg']['original'] == 'manual asset'
    backups = list(state_path.parent.glob('appearance-backup-*'))
    assert len(backups) == 1
    manifest = json.loads((backups[0] / 'manifest.json').read_text())
    assert manifest[str(theme / 'max-active.svg')] is None
    assert (backups[0] / manifest[str(rc)]).read_text().find('<size>16</size>') != -1  # other fonts still exist
    run(extra=('--policy', 'replace'))
    assert json.loads(state_path.read_text())['entries']['labwc/file/close-active.svg']['original'] == 'manual asset'
    assert override.read_text().count('# BEGIN HoloNight appearance') == 1
    # Background sync must not move its block past a later custom overlapping rule.
    override.write_text(override.read_text() + 'window.active.title.bg.color: #fedcba\n')
    before_override = override.read_text()
    appearance.write_text(fixture.replace('holonight-dark', 'holonight-light'))
    assert run()['labwc/overrides']['status'] == 'conflict'
    assert override.read_text() == before_override
    run(extra=('--policy', 'replace'))
    assert override.read_text().endswith('# END HoloNight appearance\n')
    assert 'window.active.title.bg.color: #fedcba' in override.read_text()
    # Preserve later override edits individually, release ownership, and retain unrelated rules.
    override.write_text(override.read_text().replace('window.active.title.bg.color: ', 'window.active.title.bg.color: #manual #'))
    rc.write_text(rc.read_text().replace('<size>16</size>', '<size>27</size>', 1))
    run('revert')
    assert (theme / 'close-active.svg').read_text() == 'manual asset'
    assert (theme / 'extra.txt').read_text() == 'keep extra'
    assert '# BEGIN HoloNight appearance' not in override.read_text()
    assert '#manual' in override.read_text() and 'menu.items.font: custom' in override.read_text()
    assert json.loads(state_path.read_text())['entries'] == {}
    run(extra=('--policy', 'replace'))
    # Backup failure prevents even independent GTK updates.
    unreadable = theme / 'extra.txt'
    unreadable.chmod(0)
    before = rc.read_bytes()
    try:
        assert run(extra=('--policy', 'replace'), check=False)['backup']['status'] == 'error'
        assert rc.read_bytes() == before
    finally:
        unreadable.chmod(0o600)
    # Theme selection is respected even under explicit replacement.
    rc.write_text(rc.read_text().replace('HoloNight', 'Other'))
    before = (theme / 'themerc').read_bytes()
    assert run(extra=('--policy', 'replace'))['labwc/selection']['status'] == 'delegated'
    assert (theme / 'themerc').read_bytes() == before
    runtime = root / 'holonight-session-test'
    runtime.mkdir(mode=0o700)
    effective = runtime / 'rc.xml'
    managed = dict(env, XDG_RUNTIME_DIR=str(root), HOLONIGHT_LABWC_EFFECTIVE_CONFIG=str(effective))
    legacy = json.loads(state_path.read_text())['entries']
    rc.write_text(rc.read_text().replace('Other', 'HoloNight').replace('<size>16</size>', '<size>17</size>', 1))
    source = rc.read_bytes(), override.read_bytes()
    run('labwc-render', environment=managed)
    doc = ET.parse(effective)
    assert doc.findtext('theme/font/name') == 'Inter'
    assert doc.findtext('theme/font/size') == '12'
    assert doc.findtext('theme/icon') == 'HoloNight-Dark'
    assert doc.findtext('theme/font[@place="ActiveWindow"]/size') == '17'
    assert doc.find('theme/font[@place="InactiveWindow"]/name') is None
    for policy in [(), ('--policy', 'replace')]:
        assert run(extra=policy, environment=managed)['labwc/config']['status'] == 'unchanged'
        assert (rc.read_bytes(), override.read_bytes()) == source
    for key, entry in legacy.items():
        if entry['kind'] in ('labwc-font', 'labwc-override'):
            assert json.loads(state_path.read_text())['entries'][key] == entry
    for xml in ['<labwc_config/>', '<labwc_config><theme><name>Other</name><font><size>18</size></font>'
                '<font place="MenuItem"><name>Custom</name></font></theme>'
                '<keyboard><keybind key="W-a"><action name="Execute" command="test" /></keybind></keyboard></labwc_config>']:
        rc.write_text(xml)
        run('labwc-render', environment=managed)
        stamp = effective.stat().st_mtime_ns
        assert run('status', environment=managed)['labwc/config']['status'] == 'unchanged'
        run('labwc-render', environment=managed)
        assert effective.stat().st_mtime_ns == stamp
        assert rc.read_text() == xml
    assert ET.parse(effective).findtext('theme/name') == 'Other'
    assert ET.parse(effective).findall('theme/font')[1].findtext('size') == '18'
    rc.write_text('<labwc_config><theme><icon>Adwaita</icon><font place="OnScreenDisplay">'
                  '<name>Custom</name><weight>bold</weight></font></theme></labwc_config>')
    run('labwc-render', environment=managed)
    doc = ET.parse(effective)
    assert doc.findtext('theme/name') == 'HoloNight' and doc.findtext('theme/icon') == 'Adwaita'
    assert doc.findtext('theme/font[@place="OnScreenDisplay"]/name') == 'Custom'
    assert doc.findtext('theme/font[@place="OnScreenDisplay"]/weight') == 'bold'
    valid = effective.read_bytes()
    rc.write_text('<broken>')
    run('labwc-render', check=False, environment=managed)
    assert effective.read_bytes() == valid
    pointer = root / 'config/holonight/pointer.toml'
    pointer.parent.mkdir(parents=True, exist_ok=True)
    pointer.write_text('version=1\ndevices=[{name="Test Pad", vendor=1, product=2, touchpad=true, shared=false, scrollFactor=1.5}]\n')
    for category in ('default', 'touchpad', 'Test Pad'):
        native = (f'<labwc_config><libinput><device category="{category}"><tap>no</tap>'
                  '<scrollFactor>2</scrollFactor></device></libinput></labwc_config>')
        rc.write_text(native)
        run('labwc-render', environment=managed)
        device = ET.parse(effective).findall('libinput/device')[-1]
        assert device.get('category') == 'Test Pad' and device.findtext('tap') == 'no'
        assert [item.text for item in device.findall('scrollFactor')] == ['1.5']
        assert rc.read_text() == native
    rc.write_text('<labwc_config><mouse><scrollFactor>2</scrollFactor></mouse></labwc_config>')
    assert run('labwc-render', check=False, environment=managed)['labwc/pointer']['status'] == 'error'
    pointer.unlink()
    # Managed shortcuts always start from the native file. Preserve non-binding
    # settings in every keyboard group, including labwc's case-insensitive tags.
    personal = ('<labwc_config><theme><name>Other</name></theme>'
                '<keyboard layoutScope="window"><repeatRate>35</repeatRate><default/>'
                '<keybind key="W-p"><action name="Execute" command="personal"/></keybind></keyboard>'
                '<Keyboard><repeatDelay>450</repeatDelay><KeyBind key="F8"/></Keyboard>'
                '<mouse><default/></mouse><windowRules/><desktops/></labwc_config>')
    rc.write_text(personal)
    profile = root / 'config/holonight/shortcuts.toml'
    profile.parent.mkdir(parents=True, exist_ok=True)
    shortcuts = """version = 1
enabled = true
approved = ["Super+a"]
actions = [
  {id="window.close", keys=[]},
  {id="window.fullscreen", keys=["Super+a", "Ctrl+Shift+F10"]},
  {id="custom.test", keys=["F11"], name="Test", argv=["echo", "a & b <foo>"]},
  {id="shell.launcher", keys=["Super+Return"]},
]
"""
    profile.write_text(shortcuts)
    for variant in ('labwc', 'desktop'):
        session = dict(managed, HOLONIGHT_LABWC_VARIANT=variant)
        result = run('labwc-render', environment=session)
        assert result['labwc/shortcuts/Super+Return']['status'] == 'conflict'
        doc = ET.parse(effective)
        assert doc.find('keyboard').get('layoutScope') == 'window'
        assert doc.findtext('keyboard/repeatRate') == '35'
        assert doc.findtext('Keyboard/repeatDelay') == '450'
        assert doc.find('Keyboard/KeyBind') is None and doc.find('mouse/default') is not None
        assert doc.find('windowRules') is not None and doc.find('desktops') is not None
        assert len(doc.findall('keyboard/default')) == 1
        keys = {item.get('key'): item.find('action') for item in doc.findall('keyboard/keybind')}
        assert keys['A-F4'] is None and 'W-p' not in keys
        assert len(doc.findall('keyboard/keybind[@key="W-Return"]')) == 1
        assert keys['W-Return'].get('command') == 'holonight-shortcut terminal'
        for key in ('W-a', 'C-S-F10'):
            assert keys[key].get('name') == 'ToggleFullscreen'
        assert keys['F11'].get('command') == 'holonight-shortcut dispatch custom.test'
        assert 'echo' not in effective.read_text()
        assert run('status', environment=session)['labwc/config']['status'] == 'unchanged'
        assert run('labwc-render', environment=session)['labwc/config']['status'] == 'unchanged'
        assert rc.read_text() == personal
        for combos, expected in [('[]', []), ('["Super+t", "Ctrl+t"]', ['C-t', 'W-t'])]:
            profile.write_text(shortcuts.replace('id="shell.launcher", keys=["Super+Return"]',
                                                 'id="app.terminal", keys=' + combos))
            run('labwc-render', environment=session)
            keyboard = ET.parse(effective).find('keyboard')
            assert keyboard.find('keybind[@key="W-Return"]') is not None
            assert keyboard.find('keybind[@key="W-Return"]/action') is None
            assert [item.get('key') for item in keyboard.findall('keybind')
                    if item.find('action[@command="holonight-shortcut terminal"]') is not None] == expected
        profile.write_text(shortcuts)
    # A layout switcher has priority, including over an explicitly approved key.
    profile.write_text(shortcuts.replace('Super+a', 'Super+space'))
    layout = profile.with_name('keyboard.ini')
    layout.write_text('[keyboard]\nlayouts=us;de;\nshortcut=grp:win_space_toggle\n')
    result = run('labwc-render', environment=dict(managed, HOLONIGHT_LABWC_VARIANT='desktop'))
    assert result['labwc/shortcuts/Super+space']['diagnostic'] == 'keyboard.layout'
    assert ET.parse(effective).find('keyboard/keybind[@key="W-space"]') is None
    previous = effective.read_bytes()
    profile.write_text('invalid')
    assert run('labwc-render', check=False, environment=managed)['labwc/shortcuts']['status'] == 'error'
    assert effective.read_bytes() == previous
    profile.write_text('version=1\nenabled=true\nactions=[]\napproved=[]\n')
    live = dict(managed, LABWC_PID='1000000000', TEST_MAIN_PID='1000000000', TEST_ACTIVE='active',
                TEST_RELOAD_LOG=str(reload_log))
    strict = ('--require-reload',)
    for failure in [{'TEST_RELOAD_STATUS': '1'}, {'TEST_MAIN_PID': '42'}]:
        result = run('labwc-render', strict, check=False, environment=dict(live, **failure))
        assert result['labwc/rollback']['status'] == 'restored'
        assert effective.read_bytes() == previous
    run('labwc-render', strict, environment=live)
    doc = ET.parse(effective)
    assert doc.find('keyboard/default') is not None and len(doc.findall('keyboard/keybind')) == 1
    assert doc.find('keyboard/keybind[@key="W-Return"]/action').get('command') == 'holonight-shortcut terminal'
    profile.write_text(shortcuts.replace('enabled = true', 'enabled = false'))
    run('labwc-render', strict, environment=live)
    assert ET.parse(effective).find('keyboard/keybind/action').get('command') == 'personal'
    assert rc.read_text() == personal
print('labwc CLI checks passed')
