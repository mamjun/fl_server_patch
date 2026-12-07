#!/usr/bin/env python3
"""Read CPU placement, or remove this patch's empty CPU partition after a crash."""

import argparse
import fcntl
import os
from pathlib import Path
import stat
import sys


GROUP = Path('/sys/fs/cgroup/fl_server_patch')


def text(path):
    try:
        return path.read_text(errors='replace').strip()
    except OSError as exc:
        return f'<{exc.strerror}>'


def status():
    print('CPU topology: run lscpu -e=CPU,SOCKET,CORE,NODE')
    directory = Path(f'/tmp/fl_server_patch-cpu-{os.geteuid()}')
    for report in sorted(directory.glob('world-*.threads')):
        print(f'\nLast policy snapshot ({report}; see live masks below):\n{text(report)}')
    for name in ('cpuset.cpus.partition', 'cpuset.cpus.effective',
                 'cpuset.cpus.exclusive.effective', 'cgroup.procs'):
        print(f'{GROUP / name}: {text(GROUP / name)}')
    print('\nPID\tTID\tROLE\tCPUS\tNAME')
    for process in sorted(Path('/proc').glob('[0-9]*'), key=lambda p: int(p.name)):
        try:
            if not os.path.basename(os.readlink(process / 'exe')).startswith(
                    'dontstarve_dedicated_server_nullrenderer'):
                continue
            for task in sorted((process / 'task').iterdir(), key=lambda p: int(p.name)):
                try:
                    fields = dict(line.split(':', 1) for line in (task / 'status').read_text(errors='replace').splitlines())
                    role = "main" if task.name == process.name else "worker"
                    print(f"{process.name}\t{task.name}\t{role}\t{fields['Cpus_allowed_list'].strip()}\t{fields['Name'].strip()}")
                except (OSError, KeyError, ValueError):
                    continue
        except OSError:
            continue


def cleanup():
    if os.geteuid() != 0:
        raise RuntimeError('cleanup requires root')
    directory = Path('/tmp/fl_server_patch-cpu-0')
    flags = os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC | os.O_NOFOLLOW
    fd = os.open(directory, flags)
    leases = []
    manager = -1
    try:
        mode = os.fstat(fd)
        if mode.st_uid != 0 or stat.S_IMODE(mode.st_mode) != 0o700:
            raise RuntimeError('unexpected coordinator directory owner/mode')
        manager = os.open('manager.lock', os.O_RDWR | os.O_CLOEXEC | os.O_NOFOLLOW, dir_fd=fd)
        fcntl.flock(manager, fcntl.LOCK_EX | fcntl.LOCK_NB)
        # Use the SAME lock protocol as the DSO. Keep all acquired locks until
        # cleanup completes; do not delete lock files or the namespace directory.
        for index in range(256):
            try:
                lease = os.open(f'world-{index}.lock', os.O_RDWR | os.O_CLOEXEC | os.O_NOFOLLOW, dir_fd=fd)
            except FileNotFoundError:
                continue
            leases.append(lease)
            fcntl.flock(lease, fcntl.LOCK_EX | fcntl.LOCK_NB)
        plan = os.open('plan.conf', os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW, dir_fd=fd)
        os.close(plan)  # Ownership marker must exist before touching the group.
        try:
            # rmdir refuses populated groups, child groups and symlinks.
            GROUP.rmdir()
        except FileNotFoundError:
            pass
        except OSError as exc:
            raise RuntimeError(f'cannot remove {GROUP}: {exc.strerror}; retaining plan.conf') from exc
        os.unlink('plan.conf', dir_fd=fd)
        for index in range(256):
            try:
                os.unlink(f'world-{index}.threads', dir_fd=fd)
            except FileNotFoundError:
                pass
        print('Empty CPU partition released. Lock files retained for safe coordination.')
    finally:
        for lease in leases:
            os.close(lease)
        if manager >= 0:
            os.close(manager)
        os.close(fd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('status', 'cleanup'))
    args = parser.parse_args()
    try:
        status() if args.command == 'status' else cleanup()
    except BlockingIOError:
        print('CPU coordinator/world lease is active; nothing was released.', file=sys.stderr)
        return 1
    except (OSError, RuntimeError) as exc:
        print(f'{args.command}: {exc}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
