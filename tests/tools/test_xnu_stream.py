#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Tests for tools/hosted/xnu-stream.py: Host/token checks, TURN host-ip skip, Input bounds, and WebRTC audio.

    python3 tests/tools/test_xnu_stream.py
"""
import argparse
import errno
import http.client
import importlib.util
import io
import json
import os
import socket
import struct
import tempfile
import threading
import unittest
from unittest import mock

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tools', 'hosted', 'xnu-stream.py')
spec = importlib.util.spec_from_file_location('xnu_stream', TOOL)
xnu_stream = importlib.util.module_from_spec(spec)
spec.loader.exec_module(xnu_stream)


class AllowedHostsTest(unittest.TestCase):
    def test_loopback_default(self):
        hosts = xnu_stream.allowed_hosts('127.0.0.1:8555', advertise='127.0.0.1', host_ip='10.0.0.5')
        self.assertIn('127.0.0.1:8555', hosts)
        self.assertIn('localhost:8555', hosts)
        self.assertIn('[::1]:8555', hosts)
        self.assertNotIn('10.0.0.5:8555', hosts)
        self.assertNotIn('evil.example:8555', hosts)

    def test_wildcard_and_advertise(self):
        hosts = xnu_stream.allowed_hosts('0.0.0.0:8555', advertise='203.0.113.10', host_ip='10.0.0.5')
        self.assertIn('203.0.113.10:8555', hosts)
        self.assertIn('10.0.0.5:8555', hosts)
        self.assertIn('127.0.0.1:8555', hosts)
        self.assertNotIn('0.0.0.0:8555', hosts)
        self.assertNotIn('evil.example:8555', hosts)

    def test_explicit_ip_and_port_80(self):
        hosts = xnu_stream.allowed_hosts('10.0.0.9:80', advertise='127.0.0.1')
        self.assertIn('10.0.0.9:80', hosts)
        self.assertIn('10.0.0.9', hosts)
        self.assertIn('localhost', hosts)


class ResolveHostIpTest(unittest.TestCase):
    def test_skips_udp_probe_in_turn_mode(self):
        args = argparse.Namespace(host_ip='', turn_server='turn.example:3478')
        with mock.patch.object(socket, 'socket', side_effect=AssertionError('must not open socket in TURN mode')):
            self.assertEqual(xnu_stream.resolve_host_ip(args), '')

    def test_preserves_explicit_host_ip(self):
        args = argparse.Namespace(host_ip='192.0.2.5', turn_server='')
        with mock.patch.object(socket, 'socket', side_effect=AssertionError('must not open socket when host_ip is set')):
            self.assertEqual(xnu_stream.resolve_host_ip(args), '192.0.2.5')


class InputValidationTest(unittest.TestCase):
    def _make_input(self):
        f = tempfile.NamedTemporaryFile(delete=False)
        f.close()
        self.addCleanup(os.unlink, f.name)
        inp = xnu_stream.Input(f.name)
        self.addCleanup(inp.out.close)
        return inp, f.name

    def _read_records(self, path):
        with open(path, 'rb') as f:
            raw = f.read()
        self.assertEqual(len(raw) % 8, 0)
        return [struct.unpack_from('<HHi', raw, i) for i in range(0, len(raw), 8)]

    def test_non_finite_and_out_of_range_values_do_not_raise_or_poison(self):
        inp, path = self._make_input()
        for bad in (
            None,
            [1, 2, 3],
            {'t': 'm', 'x': float('nan'), 'y': 0.5},
            {'t': 'm', 'x': float('inf'), 'y': 0.5},
            {'t': 'm', 'x': float('-inf'), 'y': 0.5},
            {'t': 's', 'x': float('nan'), 'y': 1.0},
            {'t': 's', 'x': float('inf'), 'y': 0.0},
            {'t': 'w', 'y': float('inf')},
            {'t': 'w', 'x': float('nan')},
            {'t': 'k', 'c': 'KeyA', 'd': 1, 'mods': float('inf')},
        ):
            inp.message(bad)
        # sx/sy must not be poisoned by NaN/Inf, and valid huge wheel/scroll values clamp cleanly to i32.
        inp.message({'t': 's', 'x': 10.0, 'y': -5.0})
        inp.message({'t': 'w', 'y': 10**20, 'x': -10**20})
        inp.message({'t': 'm', 'x': 0.5, 'y': 0.25})
        recs = self._read_records(path)
        self.assertIn((xnu_stream.EV_REL, xnu_stream.REL_HWHEEL_HI_RES, 30), recs)
        self.assertIn((xnu_stream.EV_REL, xnu_stream.REL_WHEEL_HI_RES, -15), recs)
        self.assertIn((xnu_stream.EV_REL, 8, 2147483647), recs)
        self.assertIn((xnu_stream.EV_REL, 6, -2147483648), recs)
        self.assertIn((xnu_stream.EV_ABS, 0, int(0.5 * 32767)), recs)

    def test_on_message_catches_overflow_and_struct_error(self):
        session = xnu_stream.Session.__new__(xnu_stream.Session)

        class RaisingInput:
            def message(self, m):
                if m == {'case': 'overflow'}:
                    raise OverflowError('too big')
                raise struct.error('out of range')

        session.input = RaisingInput()
        session.on_message(None, json.dumps({'case': 'overflow'}))
        session.on_message(None, json.dumps({'case': 'struct'}))
        session.on_message(None, 'not json')


class HttpSecurityTest(unittest.TestCase):
    def setUp(self):
        self.token = '0123456789abcdef0123456789abcdef'
        self.stop_calls = []

        class FakeWorker:
            def __init__(self):
                self.written = []
                self.stdin = self

            def poll(self):
                return None

            def write(self, data):
                self.written.append(data)

            def flush(self):
                pass

        self.worker = FakeWorker()
        self.state = {'worker': self.worker, 'stats': {'frames': 12}, 'lock': threading.Lock()}

        def stop(replaced=False):
            self.stop_calls.append(replaced)

        args = argparse.Namespace(http='127.0.0.1:0', advertise='127.0.0.1', host_ip='')
        valid_hosts = set()
        Handler = xnu_stream.make_handler(args, [], self.state, stop, lambda w: None, self.token, valid_hosts)
        self.server = xnu_stream.make_http_server('127.0.0.1:0', Handler)
        self.port = self.server.server_address[1]
        valid_hosts.update(xnu_stream.allowed_hosts('127.0.0.1:%d' % self.port, advertise='127.0.0.1'))
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.addCleanup(self._shutdown)

    def _shutdown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(2)

    def _request(self, method, path, headers=None, body=b''):
        conn = http.client.HTTPConnection('127.0.0.1', self.port, timeout=5)
        try:
            conn.putrequest(method, path, skip_host=True)
            hdrs = dict(headers or {})
            if 'Host' not in hdrs:
                hdrs['Host'] = '127.0.0.1:%d' % self.port
            if body and 'Content-Length' not in hdrs:
                hdrs['Content-Length'] = str(len(body))
            for k, v in hdrs.items():
                conn.putheader(k, v)
            conn.endheaders()
            if body:
                conn.send(body)
            resp = conn.getresponse()
            return resp.status, resp.read(), dict(resp.getheaders())
        finally:
            conn.close()

    def test_rejects_dns_rebinding_host(self):
        for method, path in (('GET', '/'), ('GET', '/stats'), ('POST', '/session'), ('POST', '/answer')):
            status, _, _ = self._request(method, path, headers={'Host': 'evil.example:%d' % self.port})
            self.assertEqual(status, 403, (method, path))
        self.assertEqual(self.stop_calls, [])

    def test_rejects_cross_origin_post(self):
        status, _, _ = self._request(
            'POST',
            '/session',
            headers={'Origin': 'http://evil.example', 'X-Xnu-Token': self.token},
        )
        self.assertEqual(status, 403)
        self.assertEqual(self.stop_calls, [])

    def test_get_page_does_not_leak_token(self):
        status, body, headers = self._request('GET', '/')
        self.assertEqual(status, 200)
        self.assertNotIn(self.token.encode(), body)
        self.assertEqual(headers.get('Referrer-Policy'), 'no-referrer')

    def test_session_and_answer_require_token(self):
        for path in ('/session', '/answer'):
            status, _, _ = self._request('POST', path, body=b'v=0')
            self.assertEqual(status, 403, path)
            status, _, _ = self._request('POST', path, headers={'X-Xnu-Token': 'wrong'}, body=b'v=0')
            self.assertEqual(status, 403, path)
        self.assertEqual(self.stop_calls, [])
        self.assertEqual(self.worker.written, [])

    def test_answer_accepts_header_or_query_token(self):
        status, _, _ = self._request('POST', '/answer', headers={'X-Xnu-Token': self.token}, body=b'v=0-header')
        self.assertEqual(status, 200)
        status, _, _ = self._request('POST', '/answer?k=' + self.token, body=b'v=0-query')
        self.assertEqual(status, 200)
        self.assertEqual(
            [json.loads(line)['sdp'] for line in self.worker.written],
            ['v=0-header', 'v=0-query'],
        )

    def test_non_ascii_token_returns_403(self):
        for path in ('/session?k=%C3%A9', '/answer?k=%C3%A9'):
            status, _, _ = self._request('POST', path, body=b'v=0')
            self.assertEqual(status, 403, path)
        status, _, _ = self._request('POST', '/answer', headers={'X-Xnu-Token': '\xe9'}, body=b'v=0')
        self.assertEqual(status, 403)
        self.assertEqual(self.stop_calls, [])
        self.assertEqual(self.worker.written, [])

    def test_ipv6_http_server_binds_and_serves(self):
        args = argparse.Namespace(http='[::1]:0', advertise='127.0.0.1', host_ip='')
        valid_hosts = set()
        Handler = xnu_stream.make_handler(args, [], self.state, lambda replaced=False: None, lambda w: None, self.token, valid_hosts)
        try:
            srv = xnu_stream.make_http_server('[::1]:0', Handler)
        except OSError as e:
            if e.errno in (errno.EAFNOSUPPORT, errno.EADDRNOTAVAIL):
                self.skipTest('IPv6 loopback unavailable: %s' % e)
            raise
        port = srv.server_address[1]
        valid_hosts.update(xnu_stream.allowed_hosts('[::1]:%d' % port, advertise='127.0.0.1'))
        t = threading.Thread(target=srv.serve_forever, daemon=True)
        t.start()
        try:
            self.assertEqual(srv.address_family, socket.AF_INET6)
            conn = http.client.HTTPConnection('::1', port, timeout=5)
            try:
                conn.request('GET', '/', headers={'Host': '[::1]:%d' % port})
                resp = conn.getresponse()
                self.assertEqual(resp.status, 200)
                resp.read()
            finally:
                conn.close()
        finally:
            srv.shutdown()
            srv.server_close()
            t.join(2)


class SessionCloseTest(unittest.TestCase):
    def test_close_replaced_logs_failure_and_releases_input(self):
        session = xnu_stream.Session.__new__(xnu_stream.Session)
        session.closed = False
        released = []
        pipe_states = []

        class FailingChannel:
            def emit(self, *_args):
                raise RuntimeError('channel not open')

        class FakeInput:
            def release_all(self):
                released.append(True)

        class FakePipe:
            def set_state(self, st):
                pipe_states.append(st)

        class FakeGst:
            class State:
                NULL = 'NULL'

        session.channel = FailingChannel()
        session.input = FakeInput()
        session.pipe = FakePipe()
        stderr = io.StringIO()
        with mock.patch.object(xnu_stream, 'Gst', FakeGst), \
             mock.patch.object(xnu_stream.os, '_exit', side_effect=SystemExit(0)) as mock_exit, \
             mock.patch('sys.stderr', stderr):
            with self.assertRaises(SystemExit):
                session.close(replaced=True)
        self.assertIn('replaced notice failed: channel not open', stderr.getvalue())
        self.assertEqual(released, [True])
        self.assertEqual(pipe_states, ['NULL'])
        mock_exit.assert_called_once_with(0)


class SoundRingTest(unittest.TestCase):
    def _make_shm(self, size=None):
        size = xnu_stream.SOUND_BYTES if size is None else size
        f = tempfile.NamedTemporaryFile(delete=False)
        f.truncate(size)
        f.close()
        self.addCleanup(os.unlink, f.name)
        return f.name

    def _write_hdr(self, path, magic, written, runs):
        with open(path, 'r+b') as f:
            f.seek(0)
            f.write(struct.pack('<IIQQ', magic, 0, written, runs))

    def _write_frames(self, path, start_frame, frames):
        with open(path, 'r+b') as f:
            for i, (l, r) in enumerate(frames):
                slot = (start_frame + i) % xnu_stream.SOUND_FRAMES
                f.seek(xnu_stream.SOUND_RING_OFF + slot * 4)
                f.write(struct.pack('<hh', l, r))

    def test_rejects_wrong_size(self):
        path = self._make_shm(size=4096)
        with self.assertRaises(ValueError):
            xnu_stream.SoundRing(path)

    def test_requires_rdwr_without_readonly_fallback(self):
        path = self._make_shm()
        with mock.patch.object(xnu_stream.os, 'open', side_effect=PermissionError(errno.EACCES, 'denied')) as m_open:
            with self.assertRaises(PermissionError):
                xnu_stream.SoundRing(path)
        self.assertEqual(m_open.call_count, 1)
        self.assertEqual(m_open.call_args[0][1], os.O_RDWR | os.O_CLOEXEC)

    def test_validate_audio_path_cases(self):
        self.assertIn('empty', xnu_stream.validate_audio_path(''))
        self.assertIn('fki.ko', xnu_stream.validate_audio_path('/dev/xnu-shm')) if not os.path.exists('/dev/xnu-shm') else None
        missing = os.path.join(tempfile.gettempdir(), 'no-such-xnu-shm-test-file')
        err = xnu_stream.validate_audio_path(missing)
        self.assertIsNotNone(err)
        self.assertNotIn('fki.ko', err)
        path = self._make_shm()
        self.assertIsNone(xnu_stream.validate_audio_path(path))
        with mock.patch.object(xnu_stream.os, 'open', side_effect=PermissionError(errno.EACCES, 'Permission denied')):
            perr = xnu_stream.validate_audio_path(path)
        self.assertIn('read/write', perr)

    def test_attach_read_wrap_restart_and_lap(self):
        path = self._make_shm()
        ring = xnu_stream.SoundRing(path)
        self.addCleanup(ring.close)

        # Before XnuAudio writes magic, nothing is emitted.
        self.assertEqual(ring.read(), b'')

        # First valid observation attaches at current written cursor without replaying stale ring contents.
        self._write_hdr(path, xnu_stream.SOUND_MAGIC, 8190, 1)
        self.assertEqual(ring.read(), b'')
        self.assertTrue(ring.discont)

        # Write 4 frames across the end of the 8192-frame ring (slots 8190, 8191, 0, 1).
        samples = [(10, -10), (20, -20), (30, -30), (40, -40)]
        self._write_frames(path, 8190, samples)
        self._write_hdr(path, xnu_stream.SOUND_MAGIC, 8194, 1)
        pcm = ring.read()
        self.assertEqual(pcm, b''.join(struct.pack('<hh', l, r) for l, r in samples))
        self.assertEqual(ring.read(), b'')

        # A new run drops unread frames and re-anchors at written.
        self._write_hdr(path, xnu_stream.SOUND_MAGIC, 8210, 2)
        self.assertEqual(ring.read(), b'')
        self.assertTrue(ring.discont)
        self._write_frames(path, 8210, [(55, -55)])
        self._write_hdr(path, xnu_stream.SOUND_MAGIC, 8211, 2)
        self.assertEqual(ring.read(), struct.pack('<hh', 55, -55))

        # Being lapped (> SOUND_FRAMES ahead) drops stale audio and re-anchors cleanly.
        self._write_hdr(path, xnu_stream.SOUND_MAGIC, 8211 + xnu_stream.SOUND_FRAMES + 5, 2)
        self.assertEqual(ring.read(), b'')
        self.assertTrue(ring.discont)

    def test_discards_torn_copy_when_lapped_mid_read(self):
        ring = xnu_stream.SoundRing.__new__(xnu_stream.SoundRing)
        ring.path = 'fake'
        ring.fd = -1
        ring.taken = 8191
        ring.runs = 1
        ring.attached = True
        ring.discont = False

        class RacingMmap(bytearray):
            def __init__(self):
                super().__init__(xnu_stream.SOUND_BYTES)
                struct.pack_into('<IIQQ', self, 0, xnu_stream.SOUND_MAGIC, 0, 8193, 1)
                self.slices = 0

            def __getitem__(self, key):
                out = bytes(super().__getitem__(key))
                if isinstance(key, slice):
                    self.slices += 1
                    if self.slices == 1:
                        # Simulate writer wrapping a full ring and overwriting slot 0 between the two slices.
                        struct.pack_into('<IIQQ', self, 0, xnu_stream.SOUND_MAGIC, 0, 8191 + xnu_stream.SOUND_FRAMES + 2, 1)
                return out

        ring.mm = RacingMmap()
        self.assertEqual(ring.read(), b'')
        self.assertTrue(ring.discont)
        self.assertEqual(ring.taken, 8191 + xnu_stream.SOUND_FRAMES + 2)

    def test_poll_hup_raises_on_pollerr(self):
        ring = xnu_stream.SoundRing.__new__(xnu_stream.SoundRing)
        ring.path = '/dev/xnu-shm'

        class ErrPoller:
            def poll(self, _timeout):
                return [(3, xnu_stream.select.POLLERR)]

        ring.poller = ErrPoller()
        with self.assertRaises(OSError):
            ring.poll_hup(0)

    def test_wait_fn_exits_early_when_closed(self):
        path = self._make_shm()
        ring = xnu_stream.SoundRing(path, wait_fn=lambda: True)
        self.assertIsNone(ring.mm)
        self.assertEqual(ring.fd, -1)
        self.assertEqual(ring.read(), b'')


class BuildPipelineTest(unittest.TestCase):
    def _args(self, **kw):
        defaults = dict(width=1280, height=720, fps=60, codec='h264', kbps=8000, audio=None)
        defaults.update(kw)
        return argparse.Namespace(**defaults)

    def test_video_only_omits_audio_branch(self):
        desc = xnu_stream.build_pipeline(self._args())
        self.assertIn('x264enc', desc)
        self.assertIn('webrtcbin name=wb bundle-policy=max-bundle', desc)
        self.assertNotIn('name=asrc', desc)
        self.assertNotIn('opusenc', desc)

    def test_audio_appends_bundled_opus_branch(self):
        desc = xnu_stream.build_pipeline(self._args(codec='vp8', audio='/dev/xnu-shm'))
        self.assertIn('vp8enc', desc)
        self.assertIn('appsrc name=asrc is-live=true format=time do-timestamp=false block=false max-buffers=0 max-bytes=19200', desc)
        self.assertIn('rate=48000,channels=2', desc)
        self.assertIn('opusenc frame-size=20 inband-fec=true', desc)
        self.assertIn('encoding-name=OPUS,clock-rate=48000,payload=97 ! wb.', desc)

    def test_page_supports_multitrack_mute_and_video_only_jitter_hint(self):
        self.assertIn('myMedia.addTrack(e.track)', xnu_stream.PAGE)
        self.assertIn('<button id=a', xnu_stream.PAGE)
        self.assertIn("e.track.kind === 'video'", xnu_stream.PAGE)
        self.assertIn('e.button === 0', xnu_stream.PAGE)
        self.assertIn('Number.isFinite(d)', xnu_stream.PAGE)
        self.assertIn('v.srcObject = null; a.hidden = true;', xnu_stream.PAGE)

    def _fake_gst(self):
        class FakeBuffer:
            def __init__(self, data):
                self.data = data
                self.pts = None
                self.duration = None
                self.flags = 0

            def set_flags(self, f):
                self.flags |= f

            @staticmethod
            def new_wrapped(data):
                return FakeBuffer(data)

        class FakeGst:
            SECOND = 1_000_000_000
            MSECOND = 1_000_000
            CLOCK_TIME_NONE = -1

            class FlowReturn:
                OK = 'OK'
                FLUSHING = 'FLUSHING'

            class BufferFlags:
                DISCONT = 1

            Buffer = FakeBuffer

        return FakeGst

    def test_audio_frames_closed_session_does_not_push(self):
        pushed = []
        session = xnu_stream.Session.__new__(xnu_stream.Session)
        session.closed = True
        session.a = argparse.Namespace(audio='/dev/xnu-shm')

        class FakeAsrc:
            def emit(self, *_a):
                pushed.append(True)
                return 'OK'

        session.asrc = FakeAsrc()
        with mock.patch.object(xnu_stream, 'Gst', self._fake_gst()):
            session.audio_frames()
        self.assertEqual(pushed, [])

    def test_audio_frames_primes_reopens_on_hup_and_sample_times_pcm(self):
        pushed = []
        opens = []
        FakeGst = self._fake_gst()
        session = xnu_stream.Session.__new__(xnu_stream.Session)
        session.closed = False
        session.a = argparse.Namespace(audio='/dev/xnu-shm')

        class FakeClock:
            def __init__(self):
                self.t = 1_000_000_000

            def get_time(self):
                return self.t

        clock = FakeClock()

        class FakePipe:
            def get_clock(self):
                return clock

            def get_base_time(self):
                return 0

        class FakeAsrc:
            def emit(self, _sig, buf):
                pushed.append(buf)
                return FakeGst.FlowReturn.OK

        class FakeRing:
            def __init__(self, path, wait_fn=None):
                idx = len(opens)
                opens.append(idx)
                self.mm = True
                self.discont = True
                self.step = 0
                self.idx = idx

            def poll_hup(self, _ms=2):
                if self.idx == 0 and self.step == 1:
                    return True
                return False

            def read(self):
                self.step += 1
                if self.idx == 0:
                    return b'\x01\x00\x02\x00' * 96   # 2 ms = 96 frames
                if self.idx == 1:
                    session.closed = True
                    return b'\x03\x00\x04\x00' * 192  # 4 ms = 192 frames after reopen
                return b''

            def close(self):
                self.mm = None

        session.pipe = FakePipe()
        session.asrc = FakeAsrc()
        stderr = io.StringIO()
        with mock.patch.object(xnu_stream, 'Gst', FakeGst),              mock.patch.object(xnu_stream, 'SoundRing', FakeRing),              mock.patch('sys.stderr', stderr):
            session.audio_frames()

        self.assertEqual(opens, [0, 1])
        self.assertIn('withdrawn', stderr.getvalue())
        self.assertEqual(len(pushed), 3)
        # 1) 20 ms silent prime
        self.assertEqual(len(pushed[0].data), xnu_stream.SOUND_RATE // 50 * 4)
        self.assertEqual(pushed[0].duration, 20_000_000)
        self.assertEqual(pushed[0].flags, FakeGst.BufferFlags.DISCONT)
        # 2) First publication: 96 frames = 2 ms
        self.assertEqual(pushed[1].duration, 2_000_000)
        self.assertEqual(pushed[1].flags, FakeGst.BufferFlags.DISCONT)
        # 3) Second publication after HUP reopen: 192 frames = 4 ms, re-anchored with DISCONT
        self.assertEqual(pushed[2].duration, 4_000_000)
        self.assertEqual(pushed[2].flags, FakeGst.BufferFlags.DISCONT)


if __name__ == '__main__':
    unittest.main()
