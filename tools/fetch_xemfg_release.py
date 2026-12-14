"""Fetch the latest stable MFG-Unlocker payload and its matching source contracts.

Only data is downloaded/read. Neither the DLL nor upstream Python code is executed.
"""
import hashlib
import io
import json
import re
import urllib.request
import zipfile
from datetime import datetime, timezone
from pathlib import Path

REPOSITORY = 'dashdogy/MFG-Unlocker'
DEFAULT_CACHE = Path(__file__).resolve().parents[1]/'third_party/_deps/mfgunlocker'
CONTRACT_FILES = (
    'generate_xess_programs.py', 'generate_xess_shaders.py',
    'cuda/generate_cuda_layers.py', 'cuda/xefg_cuda_params.h', 'cuda/cuda_layers.h',
)


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def download(url):
    request = urllib.request.Request(url, headers={'User-Agent': 'XY-Nexus-XeMFG-inputs'})
    with urllib.request.urlopen(request, timeout=90) as response:
        data = response.read(128*1024*1024 + 1)
    if len(data) > 128*1024*1024:
        raise ValueError(f'Oversized download: {url}')
    return data


def write_changed(path, data):
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + '.tmp')
    temporary.write_bytes(data)
    temporary.replace(path)


def read_cached(asi):
    """Verify the receipt, DLL and source files on every use, including offline builds."""
    receipt = asi.parent/'release-info.json'
    if not receipt.is_file():
        raise ValueError(f'Missing {receipt}; run tools/prepare_xemfg_inputs.py --fetch-only')
    info = json.loads(receipt.read_text(encoding='utf-8'))
    if (info['repository'] != REPOSITORY or not re.fullmatch(r'v?\d+\.\d+\.\d+', info['tag'])
            or sha256(asi.read_bytes()) != info['dll_sha256']):
        raise ValueError('Cached MFG-Unlocker DLL does not match its release receipt')
    for name in CONTRACT_FILES:
        if sha256((asi.parent/'source'/name).read_bytes()) != info['source_sha256'][name]:
            raise ValueError(f'Cached upstream source contract changed: {name}')
    return info


def fetch_latest(cache=DEFAULT_CACHE):
    # Never skip this check merely because an old DLL exists. Network errors fail explicitly;
    # --offline is the deliberate way to reuse a previously verified release.
    release = json.loads(download(f'https://api.github.com/repos/{REPOSITORY}/releases/latest'))
    tag = release['tag_name']
    if release['draft'] or release['prerelease'] or not re.fullmatch(r'v?\d+\.\d+\.\d+', tag):
        raise ValueError(f'Expected a stable MFG-Unlocker release, got {tag!r}')
    name = f'MFGUnlocker-{tag}.zip'
    assets = {asset['name']: asset for asset in release['assets']}
    asset = assets[name]
    sums_asset = assets['SHA256SUMS.txt']
    asi = cache/'MFGUnlocker.dll'
    try:
        cached = read_cached(asi)
    except (OSError, ValueError, KeyError):
        cached = None
    if (cached and cached['tag'] == tag and cached['release_id'] == release['id'] and cached['asset_id'] == asset['id']
            and cached['asset_digest'] == asset.get('digest')
            and cached['checksums_digest'] == sums_asset.get('digest')):
        print(f'XeMFG: {tag} is the latest stable release (verified cache)')
        return asi

    checksums = download(sums_asset['browser_download_url'])
    if sums_asset.get('digest') != 'sha256:' + sha256(checksums):
        raise ValueError('Release checksum asset does not match GitHub SHA-256')
    sums = {}
    for line in checksums.decode('ascii').splitlines():
        digest, filename = line.split(maxsplit=1)
        if not re.fullmatch('[0-9a-fA-F]{64}', digest):
            raise ValueError('Invalid release checksum row')
        sums[filename.lstrip('*')] = digest.lower()
    archive = download(asset['browser_download_url'])
    archive_sha = sha256(archive)
    if asset.get('digest') != 'sha256:' + archive_sha or sums[name] != archive_sha:
        raise ValueError('Release ZIP does not match GitHub/published SHA-256')
    # Read only the expected DLL; do not extract arbitrary ZIP paths.
    with zipfile.ZipFile(io.BytesIO(archive)) as package:
        entry = package.getinfo('MFGUnlocker.dll')
        if entry.file_size > 128*1024*1024:
            raise ValueError('Oversized MFGUnlocker.dll')
        dll = package.read(entry)
    if sha256(dll) != sums['MFGUnlocker.dll']:
        raise ValueError('Release DLL does not match published SHA-256')

    # Resolve annotated tags to a commit so cached provenance cannot drift with a moved tag.
    commit = json.loads(download(f'https://api.github.com/repos/{REPOSITORY}/commits/{tag}'))['sha']
    if not re.fullmatch('[0-9a-f]{40}', commit):
        raise ValueError('Invalid upstream commit')
    sources = {name: download(f'https://raw.githubusercontent.com/{REPOSITORY}/{commit}/source/native/xess/{name}')
               for name in CONTRACT_FILES}
    info = {
        'repository': REPOSITORY, 'tag': tag, 'commit': commit,
        'release_id': release['id'], 'published_at': release['published_at'],
        'release_url': release['html_url'], 'asset_id': asset['id'],
        'asset_url': asset['browser_download_url'], 'asset_digest': asset['digest'],
        'checksums_digest': sums_asset['digest'], 'dll_sha256': sha256(dll),
        'fetched_at': datetime.now(timezone.utc).isoformat(),
        'source_sha256': {name: sha256(data) for name, data in sources.items()},
    }
    for name, data in sources.items():
        write_changed(cache/'source'/name, data)
    write_changed(asi, dll)
    write_changed(cache/'release-info.json', (json.dumps(info, indent=2) + '\n').encode())
    print(f'XeMFG: fetched latest stable {tag}, DLL SHA-256 {info["dll_sha256"]}')
    return asi
