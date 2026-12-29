"""Check ldid resource seals on the finished arm64 TrollStore archive."""
import hashlib
import plistlib
import struct
import sys
import zipfile


def code_directories(executable):
    # Thin 64-bit Mach-O, LC_CODE_SIGNATURE, then the embedded SuperBlob.
    if executable[:4] != b'\xcf\xfa\xed\xfe':
        raise ValueError("Expected a thin 64-bit executable")
    offset = 32
    for _ in range(struct.unpack_from('<I', executable, 16)[0]):
        command, length = struct.unpack_from('<II', executable, offset)
        if command == 0x1D:
            start, size = struct.unpack_from('<II', executable, offset + 8)
            signature = executable[start:start + size]
            magic, total, count = struct.unpack_from('>III', signature)
            if magic != 0xFADE0CC0 or total > len(signature):
                raise ValueError("Invalid embedded signature")
            for index in range(count):
                position = struct.unpack_from('>I', signature, 16 + index * 8)[0]
                kind, size = struct.unpack_from('>II', signature, position)
                if kind == 0xFADE0C02:
                    if position + size > total:
                        raise ValueError("Truncated CodeDirectory")
                    yield signature[position:position + size]
            return
        offset += length


def verify_bundle(archive, prefix):
    info = archive.read(prefix + 'Info.plist')
    resources = archive.read(prefix + '_CodeSignature/CodeResources')
    binary = plistlib.loads(info)['CFBundleExecutable']
    executable = archive.read(prefix + binary)
    directories = list(code_directories(executable))
    if not directories:
        raise ValueError(prefix + "missing CodeDirectory")
    errors = set()
    # Special slots -1 and -3 bind the Info.plist and resource manifest.
    for directory in directories:
        offset, _, slots = struct.unpack_from('>III', directory, 16)
        size, kind = directory[36:38]
        digest = {1: hashlib.sha1, 2: hashlib.sha256,
                  3: hashlib.sha256, 4: hashlib.sha384}[kind]
        if slots < 3 or size != (20 if kind == 3 else digest().digest_size):
            raise ValueError(prefix + "invalid CodeDirectory slots")
        for slot, name, data in [(1, 'Info.plist', info), (3, '_CodeSignature/CodeResources', resources)]:
            start = offset - slot * size
            if directory[start:start + size] != digest(data).digest()[:size]:
                errors.add(prefix + name)

    manifest = plistlib.loads(resources)
    covered = set()
    for section in ('files', 'files2'):
        for path, seal in manifest[section].items():
            data = archive.read(prefix + path)
            if isinstance(seal, bytes):
                seal = {'hash': seal}
            if not ('hash' in seal or 'hash2' in seal):
                raise ValueError(prefix + path + ": missing resource hash")
            for key, digest in [('hash', hashlib.sha1), ('hash2', hashlib.sha256)]:
                if key in seal and digest(data).digest() != seal[key]:
                    errors.add(prefix + path)
            covered.add(path)
    # Fail if a new resource was added after signing.
    for path in archive.namelist():
        if path.startswith(prefix) and not path.endswith('/'):
            relative = path[len(prefix):]
            if relative not in (binary, '_CodeSignature/CodeResources') and relative not in covered:
                errors.add(path)
    return errors


def verify(path):
    app = 'Payload/TrollVNC.app/'
    with zipfile.ZipFile(path) as archive:
        if len(archive.namelist()) != len(set(archive.namelist())):
            raise ValueError("Duplicate archive entries")
        errors = verify_bundle(archive, app)
        if any("TV128Audio.appex" in name for name in archive.namelist()):
            raise ValueError("Unexpected legacy broadcast extension")
        if plistlib.loads(archive.read(app+'Info.plist'))['CFBundleShortVersionString'] != "10.43":
            raise ValueError("Wrong Server version")
        server = archive.read(app+'trollvncserver')
        for marker in (b'V10.43 RFB50 phase=mirrorCheck', b'V10.43 RFB50 phase=mirrorLab', b'V10.43 RFB50 phase=queueGuard',
                       b'V10.43 RFB50 phase=service135', b'V10.43 RFB50 phase=shadow135',
                       b'phase=power143', b'renewOnDown=1', b'capMs=12000', b'rxMoveUs=', b'tailSent=',
                       b'phase=onset142', b'phase=probe142', b'firstDelayNs=', b'discardNs=',
                       b'phase=key141', b'phase=idle140', b'phase=offer140', b'phase=closed140', b'phase=motion139', b'phase=echo139', b'earlyMode=', b'earlyWritten=', b'before19=', b'phase=timing137', b'phase=handoff136', b'movedTotal=', b'writtenTotal=', b'capWireP95Ms=',
                       b'maxHoldMs=', b'submitMs=', b'finishMs=', b'fast19=', b'slow19='):
            if marker not in server:
                raise ValueError("Missing V10.43 server code: " + marker.decode())
        prefs = plistlib.loads(archive.read(app+'TrollVNCPrefs.bundle/Root.plist'))
        modes = [p for p in prefs['items'] if p.get('key') == 'H264NativeMode']
        if len(modes) != 1 or modes[0].get('default') != 1 or modes[0].get('validValues') != [0,1,2]:
            raise ValueError("Expected B by default and selectable A/B/C")
    if errors:
        raise SystemExit("Resource seal mismatch:\n" + "\n".join(sorted(errors)))
    print("PASS final TrollVNC V10.43 Info.plist and resource seals")


if __name__ == '__main__':
    verify(sys.argv[1])
