"""Real native setup/launcher processes with isolated loopback release fixtures.

The test client is an argument-recording executable, not a real game join. No
PowerShell updater, game installation, registry or public release is changed.
"""
import argparse
import ctypes
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
import time
from zipfile import ZipFile, ZIP_DEFLATED


def digest(data):
    return hashlib.sha256(data).hexdigest()


def zipped(files):
    target = io.BytesIO()
    with ZipFile(target, 'w', ZIP_DEFLATED) as archive:
        for name, content in files.items():
            archive.writestr(name, content)
    return target.getvalue()


def package(files, manifest):
    records = [{'path': name, 'size': len(data), 'sha256': digest(data)} for name, data in files.items()]
    metadata = {'schemaVersion': 1, 'files': records}
    return zipped({**files, manifest: json.dumps(metadata).encode()})


def plugin():
    return b'TES3' + struct.pack('<III', 0, 0, 0)


def wait_fixture(capture, root):
    deadline = time.monotonic() + 10
    while not capture.exists() and time.monotonic() < deadline:
        time.sleep(.05)
    result = json.loads(capture.read_text(encoding='utf8'))
    assert result['cwd'] == str(root)
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.OpenProcess.restype = ctypes.c_void_p
    kernel.OpenProcess.argtypes = [ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
    kernel.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    handle = kernel.OpenProcess(0x100000, False, result['pid'])
    if handle:
        try:
            assert kernel.WaitForSingleObject(handle, 10000) == 0, 'Owned fixture did not exit'
        finally:
            kernel.CloseHandle(handle)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--setup', type=Path, required=True)
    parser.add_argument('--launcher', type=Path, required=True)
    parser.add_argument('--client-fixture', type=Path, required=True)
    options = parser.parse_args()
    setup, launcher, fixture = [path.resolve() for path in [options.setup, options.launcher, options.client_fixture]]
    with TemporaryDirectory(prefix='fetcher-native-setup-') as temporary:
        base = Path(temporary)
        root = base / 'New inställ with spaces'
        game = base / 'Owned game' / 'Data Files'
        game.mkdir(parents=True)
        for name in ['Morrowind.esm', 'Tribunal.esm', 'Bloodmoon.esm']:
            (game / name).write_bytes(plugin())
        owned = {path.name: path.read_bytes() for path in game.iterdir()}
        tools_bytes = launcher.read_bytes()
        tool_files = {'FetcherLauncher.exe': tools_bytes}
        engine_files = {'openmw.exe': fixture.read_bytes(), 'resources/vfs-mw/fixture.txt': b'test-only client resources'}
        engine_files.update({name: fixture.read_bytes() for name in ['openmw-wizard.exe', 'openmw-iniimporter.exe']})
        engine_files.update({name: b'test-only Qt dependency' for name in [
            'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Widgets.dll', 'Qt6Svg.dll', 'platforms/qwindows.dll',
            'imageformats/qsvg.dll', 'iconengines/qsvgicon.dll']})
        engine_files['qt.conf'] = b'[Paths]\nPlugins=.\nTranslations=resources/translations\n'
        client_bytes = package(engine_files, 'fetcher-client-files.json')
        archive_bytes = {'tools': tools_bytes, 'client': client_bytes}
        served_bytes = archive_bytes.copy()
        metadata_modes = {}
        requested = []
        client_responses = []
        client_cache_headers = []
        mod = zipped({'Data Files/Bootstrap.esp': plugin(), 'Data Files/meshes/fixture.nif': b'fixture'})

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                requested.append(self.path)
                if self.path.startswith('/release/'):
                    kind = self.path.rsplit('/', 1)[1]
                    name = 'FetcherLauncher.exe' if kind == 'tools' else 'fetcher-simulator.zip'
                    entry = {'name': name, 'digest': 'sha256:' + digest(archive_bytes[kind]),
                             'size': len(archive_bytes[kind]), 'browser_download_url': origin + '/archive/' + kind}
                    if metadata_modes.get(kind) == 'missing-digest':
                        entry.pop('digest')
                    if metadata_modes.get(kind) == 'wrong-size':
                        entry['size'] += 1
                    assets = [entry, entry] if metadata_modes.get(kind) == 'duplicate' else [entry]
                    data = json.dumps({'assets': assets}).encode()
                elif self.path.startswith('/archive/'):
                    data = served_bytes[self.path.rsplit('/', 1)[1]]
                    if self.path == '/archive/client':
                        client_cache_headers.append(self.headers.get('Cache-Control'))
                        if client_responses:
                            data = client_responses.pop(0)
                elif self.path == '/mod.zip':
                    data = mod
                else:
                    self.send_error(404)
                    return
                self.send_response(200)
                self.send_header('Content-Length', str(len(data)))
                self.end_headers()
                if self.path == '/archive/tools' and metadata_modes.get('tools') == 'interrupted':
                    data = data[:1024]
                self.wfile.write(data)

        server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        origin = f'http://127.0.0.1:{server.server_port}'
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        operations = 0

        def install(target=root, success=True, crash=0, fixtures=True):
            nonlocal operations
            result_file = base / 'setup-result.json'
            result_file.unlink(missing_ok=True)
            command = [str(setup), '--install', '--install-root', str(target), '--log-file', str(result_file),
                       '--launcher-release-url', origin + '/release/tools', '--client-release-url', origin + '/release/client']
            if fixtures:
                command.append('--allow-local-fixtures')
            if crash:
                command += ['--fixture-crash-after', str(crash)]
            process = subprocess.run(command, timeout=90)
            operations += 1
            if crash:
                assert process.returncode == 87
                return
            assert result_file.exists(), (f'Setup exited without a result: {process.returncode:#x}; ' +
                result_file.with_name(result_file.name + '.progress.txt').read_text(encoding='utf8'))
            result = json.loads(result_file.read_text(encoding='utf8'))
            assert (process.returncode == 0) == success, result
            return result

        def command(request, success=True):
            nonlocal operations
            request_file = base / 'request.json'
            result_file = base / 'launcher-result.json'
            request_file.write_text(json.dumps(request), encoding='utf8')
            process = subprocess.run([str(root / 'FetcherLauncher.exe'), '--install-root', str(root),
                '--allow-local-fixtures', '--request-file', str(request_file), '--log-file', str(result_file)], timeout=45)
            operations += 1
            result = json.loads(result_file.read_text(encoding='utf8'))
            assert (process.returncode == 0) == success, result
            return result

        def assert_files(files):
            for name, value in files.items():
                assert (root / name).read_bytes() == value, name

        try:
            denied = install(success=False, fixtures=False)
            assert 'loopback' in denied['error'] and requested == [] and not root.exists()
            report = install()
            assert report['installed'] and report['client']['sha256'] == digest(client_bytes)
            assert_files(tool_files | engine_files)
            assert not (root / 'fetcher-update-channel.json').exists()
            assert not (root / 'fetcher-tester-tools.json').exists()
            inventory = json.loads((root / 'fetcher-launcher-files.json').read_text())
            assert inventory['launcherRestartHandshake'] == 1 and inventory['launcherEmbeddedUi']
            assert inventory['files'] == [{'path': 'FetcherLauncher.exe', 'size': len(tools_bytes),
                                           'sha256': digest(tools_bytes)}]
            assert not list((root / '_fetcher_launcher/staging').iterdir())
            assert not any(path == '/mod.zip' for path in requested)
            prior_requests = requested.copy()
            # A stale CDN response must be discarded and retried exactly once.
            corrupt = bytes([client_bytes[0] ^ 1]) + client_bytes[1:]
            client_responses[:] = [corrupt, client_bytes]
            client_cache_headers.clear()
            retry_root = base / 'retry-success'
            assert install(retry_root)['installed']
            assert client_cache_headers == [None, 'no-cache']
            assert not list((retry_root / '_fetcher_launcher/staging').iterdir())
            client_responses[:] = [corrupt, corrupt]
            client_cache_headers.clear()
            failed_root = base / 'retry-failure'
            failure = install(failed_root, success=False)
            assert digest(corrupt) in failure['error'] and digest(client_bytes) in failure['error']
            assert client_cache_headers == [None, 'no-cache']
            assert not (failed_root / 'openmw.exe').exists()
            assert not list(failed_root.rglob('*.partial'))
            metadata_modes['client'] = 'wrong-size'
            client_cache_headers.clear()
            size_root = base / 'wrong-client-size'
            failure = install(size_root, success=False)
            assert 'expected bytes=' in failure['error']
            assert client_cache_headers == [None, 'no-cache']
            assert not (size_root / 'openmw.exe').exists()
            assert not list(size_root.rglob('*.partial'))
            metadata_modes.pop('client')
            requested[:] = prior_requests

            state = command({'op': 'init'})
            assert state['setup'] == {'clientInstalled': True, 'gameDataReady': False, 'profilePrepared': False}
            capture = root / 'launch-capture.json'
            command({'op': 'wizard'})
            assert wait_fixture(capture, root)['arguments'] == []
            capture.unlink()
            wizard = root / 'openmw-wizard.exe'
            wizard_bytes = wizard.read_bytes()
            wizard.unlink()
            assert 'Setup wizard files are missing. Install a client update' in command({'op': 'wizard'}, success=False)['error']
            wizard.write_bytes(wizard_bytes)
            command({'op': 'gameData', 'path': str(game)})
            profile = {'schemaVersion': 1, 'id': 'bootstrap-profile', 'name': 'Bootstrap profile fixture',
                'version': '1', 'host': '127.0.0.1', 'port': 25570,
                'content': ['Morrowind.esm', 'Tribunal.esm', 'Bloodmoon.esm', 'Bootstrap.esp'],
                'packages': [{'id': 'content', 'url': origin + '/mod.zip', 'sha256': digest(mod), 'dataDirs': ['Data Files']}]}
            profile_file = base / 'profile.json'
            profile_file.write_text(json.dumps(profile), encoding='utf8')
            review = command({'op': 'reviewProfile', 'path': str(profile_file)})
            command({'op': 'confirmProfile', 'token': review['profileReview']['token']})
            assert not command({'op': 'init'})['setup']['profilePrepared']
            state = command({'op': 'prepare'})
            assert all(state['setup'].values())
            assert 'account' in command({'op': 'launch'}, success=False)['error']
            command({'op': 'identity', 'account': 'Fixture Account', 'character': 'Fixture Character', 'autoEnter': True})
            command({'op': 'identity', 'account': 'invalid\nname'}, success=False)
            command({'op': 'launch'})
            capture = root / 'launch-capture.json'
            handoff = wait_fixture(capture, root)
            arguments = handoff['arguments']
            assert '--connect=127.0.0.1:25570' in arguments
            assert '--mp-account=Fixture Account' in arguments and '--mp-character=Fixture Character' in arguments
            assert '--mp-auto-enter=1' in arguments
            assert '--mp-profile-root=' + str(root / 'profiles') in arguments
            config = Path(next(value.removeprefix('--config=') for value in arguments if value.startswith('--config=')))
            content = (config / 'openmw.cfg').read_text(encoding='utf8')
            assert content.index('content=Morrowind.esm') < content.index('content=Bootstrap.esp')
            assert str(root) == handoff['cwd']
            command({'op': 'selectServer', 'host': '127.0.0.1', 'port': 25571})
            assert command({'op': 'init'})['identity'] == {}
            command({'op': 'identity', 'account': 'Other Account', 'character': ''})
            capture.unlink()
            command({'op': 'launch'})
            other = wait_fixture(capture, root)
            assert not any(argument.startswith('--mp-profile-root=') for argument in other['arguments'])
            assert '--mp-account=Other Account' in other['arguments']
            command({'op': 'selectServer', 'host': '127.0.0.1', 'port': 25570})
            assert command({'op': 'init'})['identity']['character'] == 'Fixture Character'
            markers = {'openmw.cfg': b'# personal cfg', 'settings.cfg': b'personal video settings',
                'profiles/personal/keep.bin': b'character settings', 'Data Files/personal.dds': b'custom texture',
                'mp-keys/private.key': b'synthetic marker', 'FetcherSetup.exe': b'local setup marker'}
            for name, value in markers.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(value)
            markers.update({'fetcher-update-channel.json': json.dumps({
                'clientRepository': 'Fetcher-Simulator/Fetcher-Simulator', 'clientReleaseTag': 'Fetcher-Simulator',
                'clientAssetName': 'fetcher-simulator.zip'}).encode(),
                'fetcher-canonical-fallbacks.cfg': b'fallback=Custom,1\n',
                'fetcher-simulator-umo.json': b'{}', 'fetcher-client-protection-policy.json': b'{}',
                'userdata/saves/test.omwsave': b'personal save',
                'fetcher-launcher-profiles.json': (root / 'fetcher-launcher-profiles.json').read_bytes()})
            markers['fetcher-tester-tools.json'] = json.dumps({'schemaVersion': 1, 'launcherEmbeddedUi': True,
                'files': [{'path': n, 'size': len(b), 'sha256': digest(b)} for n, b in markers.items()]}).encode()
            for name, value in markers.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(value)
            install()
            assert requested.count('/archive/tools') == 1
            assert_files(markers)
            # Keep the PE generation intact and the receipt current. Both checks used to skip repair.
            (root / 'FetcherLauncher.exe').write_bytes(tools_bytes + b'corrupt overlay')
            install()
            assert requested.count('/archive/tools') == 2
            assert_files(markers | tool_files)
            hold = root / 'hold-process'
            hold.touch()
            process = subprocess.Popen([str(root / 'openmw.exe')], cwd=root)
            try:
                time.sleep(.1)
                before = len(requested)
                denied = install(success=False)
                assert 'Close this installation' in denied['error'] and len(requested) == before
            finally:
                hold.unlink(missing_ok=True)
                process.wait(timeout=5)
            original = {name: (root / name).read_bytes() for name in tool_files | engine_files}
            metadata_modes['tools'] = 'duplicate'
            assert 'duplicate' in install(success=False)['error']
            metadata_modes['tools'] = 'missing-digest'
            install(success=False)
            metadata_modes.clear()
            initial_receipt = (root / '_fetcher_launcher/tools.json').read_bytes()
            for mode in ['bad-hash', 'missing-generation', 'wrong-architecture', 'invalid-exe', 'wrong-size', 'interrupted']:
                value = tools_bytes + b'new build'
                if mode == 'missing-generation':
                    value = fixture.read_bytes()
                if mode == 'wrong-architecture':
                    image = bytearray(value)
                    struct.pack_into('<H', image, struct.unpack_from('<I', image, 60)[0] + 4, 0x14c)
                    value = bytes(image)
                if mode == 'invalid-exe':
                    value = b'invalid PE' * 512
                metadata_modes['tools'] = mode
                archive_bytes['tools'] = value
                served_bytes['tools'] = b'corrupted response' if mode == 'bad-hash' else value
                install(success=False)
                assert_files(original | markers)
                assert (root / '_fetcher_launcher/tools.json').read_bytes() == initial_receipt
                assert not (root / '_fetcher_launcher/staging/launcher').exists()
            metadata_modes.clear()
            archive_bytes['tools'] = served_bytes['tools'] = tools_bytes
            for mode in ['protected', 'protected-setup', 'old-launcher', 'bad-inventory', 'traversal', 'wrong-platform', 'wizard-platform',
                         'openmw-wizard.exe', 'openmw-iniimporter.exe', 'platforms/qwindows.dll', 'qt.conf']:
                changed = dict(engine_files)
                if mode == 'protected':
                    changed['settings.cfg'] = b'overwrite personal settings'
                elif mode == 'old-launcher':
                    changed['FetcherLauncher.exe'] = fixture.read_bytes()
                elif mode in ['bad-inventory', 'traversal']:
                    changed['../escaped.txt' if mode == 'traversal' else 'test.txt'] = b'unsafe'
                elif mode == 'protected-setup':
                    changed['FetcherSetup.exe'] = b'overwrite setup executable'
                elif mode in ['wrong-platform', 'wizard-platform']:
                    name = 'openmw-wizard.exe' if mode == 'wizard-platform' else 'openmw.exe'
                    image = bytearray(changed[name])
                    pe = struct.unpack_from('<I', image, 60)[0]
                    image[pe + 4:pe + 6] = bytes([0x4c, 1])
                    changed[name] = image
                else:
                    changed.pop(mode)
                payload = package(changed, 'fetcher-client-files.json')
                if mode == 'bad-inventory':
                    with ZipFile(io.BytesIO(payload)) as z:
                        files = {name: z.read(name) for name in z.namelist()}
                    payload = zipped({**files, 'test.txt': b'tampered'})
                archive_bytes['client'] = served_bytes['client'] = payload
                install(success=False)
                assert_files(original | markers)
            archive_bytes['client'] = served_bytes['client'] = client_bytes
            assert not (root / '_fetcher_launcher/staging/escaped.txt').exists()
            replacement = tools_bytes + b'next same-generation release'
            archive_bytes['tools'] = served_bytes['tools'] = replacement
            for point in (1, 2):
                install(crash=point)
                assert (root / 'FetcherLauncher.exe').read_bytes() == replacement
                # Recovery runs before metadata resolution, even if retry is offline.
                metadata_modes['tools'] = 'missing-digest'
                install(success=False)
                assert_files(original | markers)
                metadata_modes.clear()
            install()
            assert_files({'FetcherLauncher.exe': replacement} | engine_files | markers)
            assert not (root / '_fetcher_launcher/staging/launcher').exists()
            assert all((game / name).read_bytes() == value for name, value in owned.items())
            print(f'PASS native bootstrap: {operations} process operations; fresh install, real launcher handoff, '
                  'owned game/profile readiness, cache repair, running-client guard, bad downloads/inventories, '
                  'protected settings, wizard handoff/missing runtime, x64 validation and interrupted-install recovery. '
                  'Recording executables only; no real Qt wizard or game join.')
        finally:
            server.shutdown()
            server.server_close()
            thread.join()


if __name__ == '__main__':
    main()
