#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Takes the full macOS system, the part Recovery does not have, out of the user's own installer package (installer.py):
#
#   system.py recovery < TAR > TAR                        Recovery's files without what the full system has in another way
#   system.py cryptex InstallAssistant.pkg IMAGE FORKS     the system cryptex: the shared cache with the frameworks' code
#   system.py files InstallAssistant.pkg I/N TAR NAMES     part I of N of the system volume's files as a tar, without those
#                                                          named in the file NAMES and without what a desktop has no use for. (They
#                                                          replace Recovery's, whose icons and symbols Apple has trimmed)
#   system.py settings DIR                                 the property lists of ours: Dock, Finder, wallpaper, services that stay off
#
# The cryptex is a RIDIFF10 patch against nothing, for an APFS image whose large files are compressed (LZBITMAP). The patch has
# their contents plain and leaves the compression to the receiver. It is not done here: IMAGE gets, where a compressed file's
# data would start, a mark {MARK, offset in FORKS, size}, and FORKS the plain contents (apfs-tar.cpp --forks reads the two).
#
# The system volume's files are Apple Archives (YAA), each on its own in pbzx.
import os, plistlib, struct, sys, tarfile
from collections import namedtuple
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from datetime import datetime
from urllib.parse import quote

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from installer import member, unpack, update_archive  # noqa: E402

CRYPTEX = 'image_patches/cryptex-system-x86_64'
MARK = b'XNULFORK'
CHUNK = 65536               # a compressed file's unit
Fork = namedtuple('Fork', 'size extent')

# Large, and either of no use here (kernels, firmware, drivers) or for what the hosted system does not have (speech, vision, printing)
SKIP = tuple('System/Library/' + x for x in (
    'AssetTypes', 'Assistant', 'Audio', 'Automator', 'DriverExtensions', 'Extensions', 'Filesystems/NetFSPlugins', 'Image Capture', 'Isp',
    'KernelCollections', 'Kernels', 'LinguisticData', 'OnBoardingBundles', 'Perl', 'Printers', 'ScreenReader', 'Speech', 'SpeechBase',
    'Templates/Data/System/Library/AssetsV2/PreinstalledAssetsV2',
    'Templates/Data/Library/Application Support/Apple/Photos', 'Templates/Data/Library/Documentation',
    'Templates/Data/Library/Ruby', 'Templates/Data/Library/WebServer', 'Video', 'CoreServices/RemoteManagement', 'CoreServices/Setup Assistant.app',
    # Apple's three encrypted programs, less mds (in Metadata.framework, with files others use): they cannot run here
    'CoreServices/SystemUIServer.app', 'CoreServices/loginwindow.app',
    # for a GPU's driver, 150 MB
    'Frameworks/QuartzCore.framework/Versions/A/Resources/default.metallib',
) + tuple(f'Frameworks/{x}.framework' for x in (
    'CreateML', 'MetalPerformancePrimitives', 'MetalPerformanceShaders', 'Ruby', 'Vision',
)) + tuple(f'PrivateFrameworks/{x}.framework' for x in (
    'AMPDevices', 'AppleDepth', 'AppleISPEmulator', 'AvatarKitContent', 'CVNLP', 'CoreFP', 'CoreHandwriting', 'CoreKE', 'CoreLSKD', 'CoreMLOdie',
    'CoreRE', 'CoreSceneUnderstanding', 'FRC', 'GPUCompiler', 'HomeKitDaemonLegacy', 'MXI', 'MediaAnalysis', 'ScreenReader',
    'SetupAssistantSupportUI', 'SiriUI', 'Slideshows', 'TextRecognition', 'TextToSpeechMauiSupport', 'ToneLibrary', 'TuriCore', 'VideoProcessing',
    'VisionCore', 'Vista', 'VisualLookUp', 'VoiceServices',
))) + tuple('usr/share/' + x for x in ('i18n', 'man', 'morphun', 'tokenizer', 'vim')) + ('usr/standalone',)
# Of Recovery's own: the full system has the shared cache and the template of the data volume, Recovery is known by BaseSystem, and
# boot.sh is the last one here. (applekeystored keeps its keys in APFS volumes; without it launchd goes on)
NOT_RECOVERY = ('System/Library/dyld', 'System/Library/BaseSystem', 'System/Library/Templates', 'usr/libexec/applekeystored',
                'usr/libexec/rc.temporaryDataVolume')
# The folders that are the data volume's (the system's list, /usr/share/firmlinks): symbolic links in Recovery
FIRMLINKS = ('AppleInternal', 'Applications', 'Library', 'System/Library/Caches', 'System/Library/Assets', 'System/Library/PreinstalledAssets',
             'System/Library/AssetsV2', 'System/Library/PreinstalledAssetsV2', 'System/Library/CoreServices/CoreTypes.bundle/Contents/Library',
             'System/Library/Speech', 'Users', 'Volumes', 'cores', 'opt', 'pkg', 'private', 'usr/local', 'usr/libexec/cups', 'usr/share/snmp')
LARGEST_PICTURE = 3 << 20   # of Desktop Pictures: the moving ones are larger
TOP = ('Applications', 'Library', 'System', 'usr')


def fail(what):
    raise SystemExit(f'system.py: {what}')


def blocks(f, end=None):
    """The unpacked blocks of the pbzx stream at f, which ends there or with the file."""
    if f.read(12)[:4] != b'pbzx':
        fail('a part of the update is not in pbzx')
    with ThreadPoolExecutor(8) as pool:
        more = True
        while more:
            batch = []
            while len(batch) < 16:
                h = f.read(16) if end is None or f.tell() < end else b''
                if len(h) < 16:
                    more = False
                    break
                batch.append(f.read(struct.unpack('>Q', h[8:])[0]))
            yield from pool.map(unpack, batch)


class Stream:
    """Reads across the blocks of an iterator."""

    def __init__(self, source):
        self.source, self.block, self.at = source, b'', 0

    def pieces(self, n):
        """The next n bytes, in pieces."""
        while n:
            if self.at == len(self.block):
                self.block, self.at = next(self.source, None), 0
                if self.block is None:
                    self.block = b''
                    fail('a part of the update ends early')
                continue
            m = min(n, len(self.block) - self.at)
            yield memoryview(self.block)[self.at:self.at + m]
            self.at += m
            n -= m

    def read(self, n):
        return b''.join(self.pieces(n))

    def skip(self, n):
        for _ in self.pieces(n):
            pass

    def ended(self):
        while self.at == len(self.block):
            self.block, self.at = next(self.source, None), 0
            if self.block is None:
                self.block = b''
                return True
        return False


def image_layout(meta):
    """RIDIFF10's metadata: the image's size, its extents that hold compressed files, and those files."""
    total, _, extents, forks = struct.unpack_from('<4Q', meta, 32)      # (after a digest of the image as Apple has it)
    extent = [struct.unpack_from('<2Q', meta, 64 + 16 * i) for i in range(extents)]
    at, files = 64 + 16 * extents, []
    for _ in range(forks):
        size, _, _, first, _, _, _ = struct.unpack_from('<5QBQ', meta, at)
        # a table of its chunks as compressed: {size, where the next one starts}, for the last one only the size
        at += 49 + 12 * ((size + CHUNK - 1) // CHUNK - 1) + 4
        files.append(Fork(size, extent[first][0]))
    if at != len(meta):
        fail('the cryptex\' metadata is not as long as what it describes: not a layout this script knows')
    return total, sorted(extent), files


def cryptex(f, image, forks):
    """f, a RIDIFF10 patch against nothing: image and forks, both new files, get what it makes."""
    head = f.read(62)
    if head[:8] != b'RIDIFF10':
        fail(f'{CRYPTEX} is not a RIDIFF10 patch')
    metadata, controls, data, end = struct.unpack_from('<4Q', head, 30)
    f.read(metadata - len(head))
    total, extents, files = image_layout(b''.join(blocks(f, controls)))
    f.read(data - f.tell())
    source = Stream(blocks(f, end))
    image.truncate(total)
    at = 0
    for x in files:
        for b in source.pieces(x.size):
            forks.write(b)
        image.seek(x.extent)
        image.write(MARK + struct.pack('<2Q', at, x.size))
        at += x.size
    at = 0
    for start, size in extents + [(total, 0)]:      # what is between the compressed files' extents
        image.seek(at)
        for b in source.pieces(start - at):
            image.write(b)
        at = start + size
    if not source.ended() or f.read(1):     # (reading to the end is what checks the zip file's CRC)
        fail(f'{CRYPTEX} has more data than its metadata describes')


SIZES = {'1': 1, '2': 2, '4': 4, '8': 8, 'A': 2, 'B': 4, 'C': 8, 'F': 4, 'G': 20, 'H': 32, 'I': 48, 'J': 64, 'S': 8, 'T': 12, '*': 0}


def entries(s):
    """The entries of an Apple Archive: (fields, [(name, size) of the data that follows, which the caller reads or skips])"""
    while not s.ended():
        magic, size = struct.unpack('<4sH', s.read(6))
        if magic not in (b'YAA1', b'AA01'):
            fail('a payload is not an Apple Archive')
        h, i, fields, data = s.read(size - 6), 0, {}, []
        while i < len(h):
            key, kind = h[i:i + 3].decode(), chr(h[i + 3])
            i += 4
            if kind == 'P':
                n, = struct.unpack_from('<H', h, i)
                fields[key] = h[i + 2:i + 2 + n].decode('utf-8', 'surrogateescape')
                i += 2 + n
                continue
            if kind not in SIZES:
                fail(f'field {key}{kind} of a payload is of an unknown kind')
            value = h[i:i + SIZES[kind]]
            i += SIZES[kind]
            fields[key] = int.from_bytes(value, 'little') if kind in '1248ABC' else value
            if kind in 'ABC':
                data.append((key, fields[key]))
        yield fields, data


def under(path, places):
    return any(path == x or path.startswith(x + '/') for x in places)


def recovery(source, out):
    with tarfile.open(fileobj=source, mode='r|', errors='surrogateescape') as a, \
            tarfile.open(fileobj=out, mode='w|', format=tarfile.GNU_FORMAT, errors='surrogateescape') as b:
        for t in a:
            if not under(t.name, NOT_RECOVERY + FIRMLINKS):
                b.addfile(t, a.extractfile(t) if t.isreg() else None)
        for x in FIRMLINKS:
            t = tarfile.TarInfo(x)
            t.type, t.mode = tarfile.DIRTYPE, 0o755
            b.addfile(t)


def wanted(path, size, have):
    return (path.split('/')[0] in TOP and path not in have and not under(path, SKIP + FIRMLINKS + NOT_RECOVERY[3:]) and
            not (path.startswith('System/Library/Desktop Pictures/') and size > LARGEST_PICTURE))


def archive_to_tar(s, out, have):
    """The archive's wanted files, links and directories, as tar members (no end of archive)."""
    for e, data in entries(s):
        kind, path, size = chr(e.get('TYP', 0)), e.get('PAT', ''), e.get('DAT', 0)
        # (links to where a Mac mounts the cryptexes: here their files are in the places the links are for)
        take = kind in 'DFL' and wanted(path, size, have) and ('/Cryptexes/' not in e.get('LNK', '') or '/Templates/' in path)
        if take:
            if 'HLC' in e and not size:
                fail(f'{path} is a hard link without data')
            t = tarfile.TarInfo(path)
            t.mode, t.uid, t.gid = e.get('MOD', 0o755), e.get('UID', 0), e.get('GID', 0)
            if kind == 'D':
                t.type = tarfile.DIRTYPE
            elif kind == 'L':
                t.type, t.linkname = tarfile.SYMTYPE, e['LNK']
            else:
                t.size = size
            out.write(t.tobuf(tarfile.GNU_FORMAT, 'utf-8', 'surrogateescape'))
        for key, n in data:
            if take and kind == 'F' and key == 'DAT':
                for b in s.pieces(n):
                    out.write(b)
                out.write(bytes(-n % 512))
            else:
                s.skip(n)


def payload(package, name, out, have):
    with update_archive(package).open(name) as f, open(out, 'wb') as o:
        archive_to_tar(Stream(blocks(f)), o, have)
    return out


def files(package, part, tar, names):
    number, count = map(int, part.split('/'))
    with open(names, encoding='utf-8', errors='surrogateescape') as f:
        have = {x.rstrip('\n').rstrip('/') for x in f}
    payloads = [m for m in update_archive(package).infolist() if '/payloadv2/payload.' in m.filename and not m.filename.endswith('.ecc')]
    if not payloads:
        fail('no system payload in the update')
    payloads.sort(key=lambda m: -m.file_size)
    with ProcessPoolExecutor(min(8, os.cpu_count())) as pool, open(tar, 'wb') as out:
        for x in pool.map(payload, *zip(*[(package, m.filename, f'{tar}.{i}', have) for i, m in enumerate(payloads[number - 1::count])])):
            with open(x, 'rb') as f:
                while b := f.read(1 << 22):
                    out.write(b)
            os.unlink(x)
        out.write(bytes(1024))


PICTURE = '/System/Library/Wallpapers/.default/DefaultAerial.jpg'
# The programs seen working here. (Without a list the Dock makes its own, with some that come from the App Store.)
DOCK = ['/System/Cryptexes/App/System/Applications/Safari'] + ['/System/Applications/' + x for x in (
    'TextEdit', 'Preview', 'Calculator', 'Chess', 'Utilities/Terminal', 'Utilities/Activity Monitor', 'Utilities/Disk Utility')]


# Services that launchd does not start (it keeps such a list for `launchctl disable`)
OFF = (
    # for hardware that is not there. Without its hardware watchdogd dies, and XNU panics when it does the third time
    'watchdogd AppleCredentialManagerDaemon BlueTool IFCStart WirelessRadioManager accessoryupdaterd airportd bluetoothd corerepaird '
    'dfrRecoveryd firmwaresyncd iomfb_bics_daemon iomfb_fdr_loader lightsoutmanagementRecoveryOSd mobile.keybagd peakpowermanagerd '
    'thermalmonitord ucupdate.plist usbmuxd wifiFirmwareLoader '
    # Recovery's
    'DumpPanicRecoveryOS InstallerProgress installer.instlogd recoverylogd '
    # encrypted programs, which only a Mac runs
    'loginwindow metadata.mds metadata.mds.index metadata.mds.index.readonly metadata.mds.scan metadata.mds.spindump '
    # updates, statistics and cloud services: nobody is signed in, and the system volume stays as it is
    'AirPlayXPCHelper AppSSODaemon DumpPanic Kerberos.digest-service ManagedClient ManagedClient.startup PerfPowerServices UpdateSettings '
    'XProtect.daemon.scan.startup analyticsd applekeystored apsd backupd biomed cloudd configureLocalKDC coreduetd corespeechd_system eligibilityd '
    'findmy.findmybeaconingd icloud.findmydeviced locationd mdmclient.daemon mobile.softwareupdated modelcatalogd netbiosd nfsconf '
    'security.cryptexd security.xprotectd softwareupdated suhelperd systemstats.analysis triald.system warmd '
    # (dies without loginwindow)
    'logind').split()
# The same for the user's session: iCloud, accounts, phones, suggestions, usage statistics, languages and shops
OFF_SESSION = (
    'AOSHeartbeat AOSPushRelay AirPlayUIAgent AppSSOAgent BiomeAgent CommCenter ContextStoreAgent ManagedClientAgent.agent '
    'ManagedClientAgent.enrollagent ManagedSettingsAgent Maps.mapspushd Maps.mapssyncd ModelCatalogAgent SafariBookmarksSyncAgent '
    'ScreenTimeAgent ScriptMenuApp SecureBackupDaemon Siri.agent SiriTTSTrainingAgent SoftwareUpdateNotificationManager Spotlight '
    'StatusKitAgent SystemUIServer.agent TMHelperAgent UsageTrackingAgent amsaccountsd amsengagementd '
    'amsondevicestoraged ap.adprivacyd ap.promotedcontentd appleaccountd appleidsetupd appleseed.seedusaged '
    'appleseed.seedusaged.postinstall appstoreagent askpermissiond asktod assistant_cdmd assistant_service assistantd biomesyncd bird '
    'callhistoryd callintelligenced cloudd cloudphotod cloudsettingssyncagent companiond corespeechd corespotlightd diagnostics_agent '
    'duetexpertd familycircled familynotificationd feedbackd financed findmy.findmylocateagent followupd frauddefensed gamed '
    'generativeexperiencesd geoanalyticsd homed homeenergyd iCloudNotificationAgent iCloudUserNotificationsd icloudmailagent '
    'icloud.findmydeviced.findmydevice-user-agent icloud.searchpartyuseragent identityservicesd imagent imcore.imtransferagent '
    'intelligencecontextd intelligenceflowd intelligenceplatformd intelligencetasksd itunescloudd knowledge-agent '
    'knowledgeconstructiond mediaanalysisd naturallanguaged newsd parsec-fbf parsecd passd peopled photoanalysisd photolibraryd '
    'proactived proactiveeventtrackerd progressd rapportd remindd replicatord routined sharingd siriactionsd siriinferenced '
    'siriknowledged sociallayerd spotlightknowledged suggestd telephonyutilities.callservicesd textunderstandingd tipsd translationd '
    'transparencyd triald videosubscriptionsd voicebankingd watchlistd weatherd '
    # it has every program wait until loginwindow says that the login is over
    'talagent').split()
DATA = 'System/Library/Templates/Data/'
HOME = DATA + 'private/var/root/'
KEYCHAIN = '/var/root/Library/Keychains/login.keychain-db'


def settings(now):
    """What the system volume has of ours, most of it in the template of the data volume: {path: property list}"""
    picture = {'type': 'imageFile', 'url': {'relative': 'file://' + PICTURE}}
    choice = {'Provider': 'com.apple.wallpaper.choice.image', 'Files': [], 'Configuration': plistlib.dumps(picture, fmt=plistlib.FMT_BINARY)}
    # (the default is a film, which the wallpaper agent downloads: half a GB)
    everywhere = {'Type': 'linked', 'Linked': {'LastSet': now, 'LastUse': now, 'Content': {
        'Choices': [choice], 'EncodedOptionValues': '$null', 'Shuffle': '$null'}}}
    return {
        # Recovery's program that makes the Aqua session. It stops the machine when it had to make root's keychain itself
        'System/Library/LaunchDaemons/com.apple.recoveryosd.plist': {
            'Label': 'com.apple.recoveryosd', 'KeepAlive': True, 'ProcessType': 'App', 'EnablePressuredExit': False,
            'ProgramArguments': ['/bin/sh', '-c', '[ -s "$0" ] || security create-keychain -p "" "$0"; exec /usr/libexec/recoveryosd', KEYCHAIN],
            # (its messages, in the console's log)
            'EnvironmentVariables': {'HOME': '/var/root', 'USER': 'root', 'OS_ACTIVITY_DT_MODE': '1'}, 'StandardErrorPath': '/dev/console'},
        DATA + 'private/var/db/com.apple.xpc.launchd/disabled.plist': {'com.apple.' + x: True for x in OFF},
        DATA + 'private/var/db/com.apple.xpc.launchd/disabled.0.plist': {'com.apple.' + x: True for x in OFF_SESSION},
        HOME + 'Library/Application Support/com.apple.wallpaper/Store/Index.plist':
            {'AllSpacesAndDisplays': everywhere, 'SystemDefault': everywhere, 'Displays': {}, 'Spaces': {}},
        HOME + 'Library/Preferences/com.apple.dock.plist': {'version': 1, 'persistent-apps': [
            {'tile-type': 'file-tile', 'tile-data': {'file-label': os.path.basename(x), 'file-data': {
                '_CFURLString': 'file://' + quote(x) + '.app/', '_CFURLStringType': 15}}} for x in DOCK]},
        # the system's two memory disks are not worth an icon each, and "Recents" needs Spotlight
        HOME + 'Library/Preferences/com.apple.finder.plist': {
            'ShowHardDrivesOnDesktop': False, 'ShowExternalHardDrivesOnDesktop': False, 'NewWindowTarget': 'PfHm'},
    }


def main():
    a = sys.argv[1:]
    if len(a) == 4 and a[0] == 'cryptex':
        with member(update_archive(a[1]), CRYPTEX) as f, open(a[2], 'wb') as image, open(a[3], 'wb') as forks:
            cryptex(f, image, forks)
    elif len(a) == 5 and a[0] == 'files':
        files(*a[1:])
    elif a == ['recovery']:
        recovery(sys.stdin.buffer, sys.stdout.buffer)
    elif len(a) == 2 and a[0] == 'settings':
        for path, plist in settings(datetime.now()).items():
            os.makedirs(os.path.dirname(os.path.join(a[1], path)), exist_ok=True)
            with open(os.path.join(a[1], path), 'wb') as f:
                plistlib.dump(plist, f, fmt=plistlib.FMT_BINARY)
    else:
        raise SystemExit('usage: system.py recovery | cryptex PKG IMAGE FORKS | files PKG I/N TAR NAMES | settings DIR')


if __name__ == '__main__':
    main()
