#!/usr/bin/env python3
"""Build the pinned ldid signer library and its static dependencies for enuma (arm64 iOS 16.5/17).

Adapted from UniXNU-upstream/scripts/appsync/signer.py (AGPL-3.0-or-later / GPL-3.0).
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parent
SOURCES = json.loads((ROOT / 'signer-sources.json').read_text())
LIBRARY = 'libunixnu-ldid.dylib'
INSTALL_NAME = '/usr/lib/' + LIBRARY
EXPORTS = ('_unixnu_ldid_sign_bundle', '_unixnu_ldid_sign_bundle_ident')
OPENSSL_CONFIG = '''my %targets = (
    "unixnu-ios" => {
        inherit_from     => [ "ios-common" ],
        cflags           => add("-fno-common"),
        lib_cppflags     => add("-DL_ENDIAN"),
        bn_ops           => "SIXTY_FOUR_BIT_LONG RC4_CHAR",
    },
);
'''


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(*args, **kwargs):
    return subprocess.run([str(arg) for arg in args], check=True, **kwargs)


def install(library, output):
    output.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(library, output)
    output.chmod(0o755)


def build(output, host=False):
    cache = ROOT / '.cache/appsync-signer'
    cache.mkdir(parents=True, exist_ok=True)
    sdk_name = 'macosx' if host else 'iphoneos'
    sdk = subprocess.check_output(['xcrun', '--sdk', sdk_name, '--show-sdk-path'], text=True).strip()
    target = 'x86_64-apple-macos12.0' if (host and os.uname().machine == 'x86_64') else ('arm64-apple-macos12.0' if host else 'arm64-apple-ios16.5')
    openssl_target = ('darwin64-x86_64-cc' if (host and os.uname().machine == 'x86_64') else ('darwin64-arm64-cc' if host else 'unixnu-ios'))
    identity = dict(sources=SOURCES, builder=sha(__file__), wrapper=sha(ROOT / 'ldid-library.cpp'), sdk=sdk,
                    target=target, openssl_target=openssl_target, ldid_patch=sha(ROOT / 'ldid-adhoc.patch'),
                    compiler=subprocess.check_output(['xcrun', 'clang', '--version'], text=True))
    key = hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()[:16]
    destination = cache / key
    library, report = destination / LIBRARY, destination / 'build.json'
    tool = destination / 'ldid-tool'
    if (report.is_file() and library.is_file() and json.loads(report.read_text())['sha256'] == sha(library) and
            (not host or tool.is_file())):
        install(library, output)
        return json.loads(report.read_text())
    archives = cache / 'sources'
    archives.mkdir(exist_ok=True)

    def fetch(item):
        name, record = item
        archive = archives / (record['directory'] + '.tar.gz')
        if not archive.is_file():
            with urllib.request.urlopen(record['url'], timeout=120) as response:
                data = response.read()
            if hashlib.sha256(data).hexdigest() != record['sha256']:
                raise ValueError('source archive digest mismatch: ' + name)
            archive.write_bytes(data)
        if sha(archive) != record['sha256']:
            raise ValueError('source archive digest mismatch: ' + name)
        return name, archive

    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        fetched = dict(pool.map(fetch, SOURCES.items()))
    destination.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='build-', dir=destination) as tmp:
        work = Path(tmp)
        sources = {}
        for name, archive in fetched.items():
            with tarfile.open(archive) as source:
                if sys.version_info >= (3, 12):
                    source.extractall(work, filter='data')
                else:
                    source.extractall(work)
            sources[name] = work / SOURCES[name]['directory']
        flags = ['-target', target, '-isysroot', sdk, '-O2']
        crypto_key = hashlib.sha256(json.dumps([SOURCES['openssl'], sdk, target, openssl_target,
                                                OPENSSL_CONFIG, identity['compiler']]).encode()).hexdigest()[:16]
        crypto = cache / ('crypto-' + crypto_key)
        crypto_record = crypto / 'sha256'
        if not (crypto_record.is_file() and (crypto / 'libcrypto.a').is_file() and
                crypto_record.read_text() == sha(crypto / 'libcrypto.a')):
            build_dir = work / 'crypto'
            build_dir.mkdir()
            configure = [openssl_target]
            if not host:
                config = build_dir / 'unixnu-ios.conf'
                config.write_text(OPENSSL_CONFIG)
                configure = ['--config=' + str(config), openssl_target]
            env = dict(os.environ, CC='xcrun clang', CFLAGS=' '.join(flags),
                       AR='xcrun ar', RANLIB='xcrun ranlib')
            run('perl', sources['openssl'] / 'Configure', *configure,
                'no-shared', 'no-tests', 'no-apps', 'no-asm', 'no-module', 'no-engine',
                '--prefix=' + str(build_dir / 'install'), cwd=build_dir, env=env)
            run('make', '-j' + str(min(os.cpu_count() or 4, 8)), 'build_libs', cwd=build_dir, env=env)
            crypto.mkdir(exist_ok=True)
            shutil.copytree(sources['openssl'] / 'include', crypto / 'include', dirs_exist_ok=True)
            shutil.copytree(build_dir / 'include', crypto / 'include', dirs_exist_ok=True)
            shutil.copyfile(build_dir / 'libcrypto.a', crypto / 'libcrypto.a')
            crypto_record.write_text(sha(crypto / 'libcrypto.a'))
        plist = sources['libplist']
        config = work / 'config.h'
        config.write_text('\n'.join('#define ' + name + ' 1' for name in (
            'HAVE_STRDUP', 'HAVE_STRNDUP', 'HAVE_STRERROR', 'HAVE_GMTIME_R', 'HAVE_LOCALTIME_R',
            'HAVE_TIMEGM', 'HAVE_STRPTIME', 'HAVE_MEMMEM', 'HAVE_TM_TM_GMTOFF', 'HAVE_TM_TM_ZONE',
            '__LITTLE_ENDIAN__')) + '\n#define PACKAGE_VERSION "2.7.0"\n')
        objects = []
        for source in sorted((plist / 'src').glob('*.c')) + sorted((plist / 'libcnary').glob('*.c')):
            obj = work / (source.stem + '.o')
            run('xcrun', 'clang', *flags, '-DHAVE_CONFIG_H', '-DLIBPLIST_STATIC', '-I', work,
                '-I', plist / 'include', '-I', plist / 'src', '-I', plist / 'libcnary/include', '-c', source, '-o', obj)
            objects.append(obj)
        run('xcrun', 'ar', 'rcs', work / 'libplist.a', *objects)
        ldid = sources['ldid']
        run('patch', '-p1', '-i', ROOT / 'ldid-adhoc.patch', cwd=ldid)
        run('xcrun', 'clang++', *flags, '-std=c++11', '-fvisibility=hidden', '-DLDID_VERSION="UniXNU-af86971"',
            '-I', ldid, '-I', crypto / 'include', '-I', plist / 'include',
            '-c', ROOT / 'ldid-library.cpp', '-o', work / 'ldid-library.o')
        run('xcrun', 'clang++', *flags, '-dynamiclib', work / 'ldid-library.o', crypto / 'libcrypto.a',
            work / 'libplist.a', '-install_name', INSTALL_NAME,
            *[f'-Wl,-exported_symbol,{sym}' for sym in EXPORTS],
            '-Wl,-dead_strip', '-o', work / LIBRARY)
        exported = sorted(subprocess.check_output(['xcrun', 'nm', '-gU', '-j', str(work / LIBRARY)], text=True).split())
        if exported != sorted(EXPORTS):
            raise ValueError('signer library exports mismatch (expected ' + ', '.join(EXPORTS) + '): ' + ' '.join(exported))
        shutil.copyfile(work / LIBRARY, library)
        library.chmod(0o755)
        if host:
            run('xcrun', 'clang++', *flags, '-std=c++11', '-DLDID_VERSION="UniXNU-af86971"',
                '-I', ldid, '-I', crypto / 'include', '-I', plist / 'include',
                '-c', ldid / 'ldid.cpp', '-o', work / 'ldid.o')
            run('xcrun', 'clang++', *flags, work / 'ldid.o', crypto / 'libcrypto.a', work / 'libplist.a',
                '-o', tool)
            tool.chmod(0o755)
        shutil.copyfile(work / 'libplist.a', destination / 'libplist.a')
        shutil.copyfile(work / 'ldid-library.o', destination / 'ldid-library.o')
        shutil.copyfile(crypto / 'libcrypto.a', destination / 'libcrypto.a')
        licenses = destination / 'licenses'
        licenses.mkdir(exist_ok=True)
        for name, candidates in {'ldid': ['COPYING', 'LICENSE'], 'openssl': ['LICENSE.txt'],
                                 'libplist': ['COPYING.LESSER', 'COPYING']}.items():
            for filename in candidates:
                source = sources[name] / filename
                if source.is_file():
                    shutil.copyfile(source, licenses / (name + '-' + filename))
        record = dict(identity, sha256=sha(library), library=INSTALL_NAME, exports=list(EXPORTS), cache=str(destination))
        if host:
            record['tool'] = str(tool)
        report.write_text(json.dumps(record, indent=2) + '\n')
    install(library, output)
    return record


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', action='store_true')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    print(json.dumps(build(args.output.resolve(), args.host), indent=2))
