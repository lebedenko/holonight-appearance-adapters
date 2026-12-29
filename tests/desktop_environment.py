# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrii L <lebeden@gmail.com>
"""Private desktop paths for CLI tests."""
import os
from pathlib import Path
import sys


def isolated(root):
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(('HOLONIGHT_', 'LABWC_', 'GSETTINGS_', 'CA_TEST_', 'TEST_'))
           and key not in ('GTK_THEME', 'XCURSOR_THEME', 'WAYLAND_DISPLAY', 'DISPLAY')}
    for key, directory in dict(HOME='home', XDG_CONFIG_HOME='config', XDG_DATA_HOME='data',
                               XDG_STATE_HOME='state', XDG_RUNTIME_DIR='runtime',
                               XDG_CACHE_HOME='cache', XDG_CONFIG_DIRS='system').items():
        path = root / directory
        path.mkdir(mode=0o700, exist_ok=True)
        env[key] = str(path)
    return dict(env, GSETTINGS_BACKEND='keyfile', DBUS_SESSION_BUS_ADDRESS='unix:path=' + str(root / 'no-bus'))


if __name__ == '__main__':
    os.execve(sys.argv[2], sys.argv[2:], isolated(Path(sys.argv[1])))
