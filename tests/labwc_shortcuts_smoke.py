#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
"""Optional isolated shortcut activation test for stock and Desktop labwc."""
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def wait_for(condition):
    for _ in range(100):
        if condition():
            return
        time.sleep(.05)
    raise RuntimeError('Timed out waiting for the private compositor')


def verify(adapter, binary, variant, helper, root):
    runtime = root / 'runtime'
    runtime.mkdir(mode=0o700)
    session = runtime / 'holonight-session-test'
    session.mkdir(mode=0o700)
    config = root / 'config/labwc'
    config.mkdir(parents=True)
    profile = root / 'config/holonight/shortcuts.toml'
    profile.parent.mkdir()
    effective = session / 'rc.xml'
    env = dict(HOME=str(root), XDG_CONFIG_HOME=str(root/'config'), XDG_CONFIG_DIRS=str(root/'system'),
               XDG_RUNTIME_DIR=str(runtime), WLR_BACKENDS='headless', WLR_RENDERER='pixman',
               WLR_HEADLESS_OUTPUTS='1', LABWC_UPDATE_ACTIVATION_ENV='0', PATH=f'{root}:/usr/bin',
               HOLONIGHT_LABWC_EFFECTIVE_CONFIG=str(effective), HOLONIGHT_LABWC_VARIANT=variant,
               HOLONIGHT_SESSION_RUN_DIR=str(session), DBUS_SESSION_BUS_ADDRESS=f'unix:path={runtime}/bus')
    personal = ('<labwc_config><keyboard><keybind key="W-j">'
                '<action name="Execute" command="log-event personal"/>'
                '</keybind></keyboard></labwc_config>')
    (config / 'rc.xml').write_text(personal)
    (root / 'holonight-shortcut').symlink_to(Path(helper).resolve(strict=True))
    (root / 'holonight-appearance-adapter').symlink_to(Path(adapter).resolve(strict=True))
    dispatch = root / 'log-event'
    dispatch.write_text('#!/bin/sh\necho "$*" >> "$HOME/events"\n')
    dispatch.chmod(0o700)
    apps = root / '.local/share/applications'
    apps.mkdir(parents=True)
    (apps / 'probe.desktop').write_text('[Desktop Entry]\nType=Application\nName=Probe\nExec=log-event application\n')
    for name in ('first', 'second'):
        (apps / f'{name}.desktop').write_text(
            f'[Desktop Entry]\nType=Application\nName=Terminal\nExec=log-event {name} --flag\n')
    keys = """version=1
enabled=true
approved=[]
actions=[
 {id="custom.test",name="Test",argv=["log-event","literal $HOME"],keys=["Super+j","Super+k"]},
 {id="app.terminal",keys=["Super+t"]},
 {id="app.probe",desktop="probe.desktop",keys=["Super+u"]}
]
"""
    profile.write_text(keys)
    render = [adapter, 'labwc-render', '--appearance', str(profile.with_name('appearance.toml')), '--json']
    subprocess.run(render, env=env, check=True)
    compositor = subprocess.Popen([binary, '-C', str(config), '-c', str(effective), '-V'], env=env)
    try:
        socket = runtime / 'wayland-0'
        wait_for(socket.is_socket)
        env.update(WAYLAND_DISPLAY=str(socket), LABWC_PID=str(compositor.pid))
        systemctl = root / 'systemctl'
        systemctl.write_text(f"""#!/bin/sh
case "$2" in
  show) echo ActiveState=active; echo MainPID={compositor.pid} ;;
  reload) kill -HUP {compositor.pid} ;;
  *) exit 1 ;;
esac
""")
        systemctl.chmod(0o700)
        (session / 'pointer-v1').touch()
        (session / 'finalized').touch()
        pointer = profile.with_name('pointer.toml')
        pointer.write_text('version=1\ndevices=[{name="Example Pad",vendor=1,product=2,touchpad=true,shared=false,tap=false}]\n')
        subprocess.run([helper, 'pointer-apply', variant], env=env, check=True, timeout=20)
        assert 'Example Pad' in effective.read_text()
        pointer.write_text('version=1\ndevices=[]\n')
        subprocess.run([helper, 'pointer-apply', variant], env=env, check=True, timeout=20)
        assert 'Example Pad' not in effective.read_text()
        events = root / 'events'
        expected = []

        def press(key, action):
            expected.append(action)
            subprocess.run(['wlrctl', 'keyboard', 'type', key, 'modifiers', 'SUPER'], env=env, check=True, timeout=5)
            wait_for(lambda: events.exists() and events.read_text().splitlines() == expected)

        press('j', 'literal $HOME')
        press('k', 'literal $HOME')
        press('u', 'application')
        for name in ('first', 'first', 'second'):
            (root / 'config/mimeapps.list').write_text(
                f'[Default Applications]\napplication/x-terminal-emulator={name}.desktop;\n')
            press('t', f'{name} --flag')
        profile.write_text(keys.replace('enabled=true', 'enabled=false'))
        (session / 'finalized').touch()
        subprocess.run([helper, 'apply', variant], env=env, check=True, timeout=20)
        time.sleep(.3)
        press('j', 'personal')
        assert (config / 'rc.xml').read_text() == personal
        print(f'{variant} startup, custom command, alternatives, app launch, reload and binding restoration passed')
    finally:
        compositor.terminate()
        compositor.wait(timeout=5)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='holonight-labwc-keys-') as directory:
        verify(*sys.argv[1:], Path(directory))
