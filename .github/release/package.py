"""Build the eight-file panel installer from the checked-out release commit."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


library, version, revision, dest = sys.argv[1:]
library, dest = Path(library), Path(dest)
root = Path(__file__).resolve().parents[2]
with TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    subprocess.run(['objcopy', '--dump-section', f'.fl_patch_version={tmp}/version',
                    '--dump-section', f'.fl_patch_metadata={tmp}/metadata',
                    library, tmp / 'copy.so'], check=True)
    build_id = f'{version}+g{revision}'
    if (tmp / 'version').read_bytes() != build_id.encode() + b'\0':
        raise ValueError('Unexpected embedded patch version')
    metadata = json.loads((tmp / 'metadata').read_bytes().removesuffix(b'\0'))
config = metadata['default_config'].encode()
if config != (root / 'fl_server_patch.conf').read_bytes() or metadata['schema'] != json.loads((root / 'fl_server_patch.schema.json').read_bytes()):
    raise ValueError('Embedded settings differ from release sources')
guide = (root / 'docs/使用说明.md').read_text(encoding='utf-8').replace('@BUILD_VERSION@', build_id)
plain = re.sub(r'^#{1,6} ', '', guide, flags=re.M).replace('`', '').replace('**', '')
files = {'fl_server_patch.so': library.read_bytes(), 'fl_server_patch.conf': config,
         'fl_server_patch_cpu.conf': (root / 'fl_server_patch_cpu.conf').read_bytes(),
         'README.md': (root / 'README.md').read_bytes(), '使用说明.md': guide.encode(),
         '使用说明.txt': plain.encode(), 'LICENSE.txt': (root / 'LICENSE').read_bytes(),
         'THIRD_PARTY_NOTICES.md': (root / 'THIRD_PARTY_NOTICES.md').read_bytes()}
archive = dest / f'fl_server_patch-{version}-linux-x86_64-panel.zip'
with ZipFile(archive, 'w') as package:
    for name, data in files.items():
        limit = 64 * 1024**2 if name == 'fl_server_patch.so' else 128 * 1024
        if not 0 < len(data) <= limit:
            raise ValueError(f'Unexpected entry size: {name}')
        entry = ZipInfo(name)
        entry.external_attr = 0o100644 << 16
        package.writestr(entry, data, compress_type=ZIP_DEFLATED)
with ZipFile(archive) as package:
    if archive.stat().st_size > 64 * 1024**2 or package.namelist() != list(files) or any(package.read(n) != d for n, d in files.items()):
        raise ValueError('Installer verification failed')
digest = hashlib.sha256(archive.read_bytes()).hexdigest()
notes = [f'Linux x86-64 面板安装包：`{archive.name}`。', f'构建版本 `{build_id}`。', f'SHA-256 `{digest}`。']
if 'workshop_manifest_verify' in metadata['default_config']:
    notes.insert(1, '要保留手动修改的创意工坊 Mod，请在启动前设置 `workshop_manifest_verify = false`，否则文件可能被覆盖。')
(dest / 'release-notes.md').write_text('\n\n'.join(notes) + '\n', encoding='utf-8')
