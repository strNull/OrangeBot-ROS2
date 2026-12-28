"""Exercise real HTTP framing with memory-only sockets and stubbed binaries."""

import io
import json
import os
import shutil
import subprocess
import unittest
from unittest.mock import Mock, patch
import wave

from orangebot_voice.providers import ProviderError, _decode, make_provider


PCM = b'\x10\x00' * 32000


def response(body, mime='application/json', status=200, length=None):
    data = body if isinstance(body, bytes) else json.dumps(body).encode()
    headers = (
        f'HTTP/1.1 {status} test\r\nContent-Type: {mime}\r\n'
        f'Content-Length: {len(data) if length is None else length}\r\n\r\n'
    )
    sock = Mock()
    sock.makefile.return_value = io.BytesIO(headers.encode() + data)
    return sock


def request(sock):
    sent = b''.join(c.args[0] for c in sock.sendall.call_args_list)
    return sent.split(b'\r\n\r\n', 1)


class ProviderTests(unittest.TestCase):
    def setUp(self):
        self.connect = self.enterContext(patch('socket.create_connection'))
        self.run = self.enterContext(patch('subprocess.run'))
        self.enterContext(patch.dict(os.environ, {
            'ORANGEBOT_WHISPER_MODEL': __file__,
            'ORANGEBOT_ALLOW_WEBHOST': '1',
            'ORANGEBOT_WEBHOST_URL': 'http://127.0.0.1:8123',
            'ORANGEBOT_WEBHOST_TOKEN': 'example',
            'ORANGEBOT_MODEL_PROFILE': 'demo',
        }))

    def test_default_mock_never_starts_a_service(self):
        backend = make_provider()
        tone = backend.tts(backend.chat(backend.asr(PCM)))
        self.assertEqual(len(tone), 16000)
        self.assertTrue(any(tone))
        self.assertEqual(tone, backend.tts('重复'))
        self.connect.assert_not_called()
        self.run.assert_not_called()

    def test_all_backends_validate_input_before_io(self):
        for mode in ('mock', 'webhost', 'local'):
            backend = make_provider(mode)
            with self.assertRaises(ProviderError):
                backend.asr(PCM[:-2])
            for invalid in ('', ' ', '🌍' * 501, '\0', '\ud800'):
                for stage in (backend.chat, backend.tts):
                    with self.assertRaises(ProviderError):
                        stage(invalid)
        self.connect.assert_not_called()
        self.run.assert_not_called()

    def test_no_implicit_fallback_or_remote_urls(self):
        with self.assertRaises(ProviderError):
            make_provider('unknown')
        with patch.dict(os.environ, {}, clear=True):
            for mode in ('local', 'webhost'):
                with self.assertRaises(ProviderError):
                    make_provider(mode)
        for url in ('', 'http://example.org', 'http://127.0.0.1:65536',
                    'http://127.0.0.1:8@host', 'http://127.0.0.1:9/path'):
            with patch.dict(os.environ, ORANGEBOT_WEBHOST_URL=url):
                with self.assertRaises(ProviderError):
                    make_provider('webhost')
        with patch.dict(os.environ, ORANGEBOT_WEBHOST_TOKEN='a\r\nb'):
            with self.assertRaises(ProviderError):
                make_provider('webhost')
        self.connect.assert_not_called()

    def test_webhost_audio_and_chat_contracts(self):
        asr = response({'text': '你好'})
        chat = response({
            'speechText': '回答', 'reply': 'other', 'status': 'completed',
        })
        tts = response(b'mp3', 'audio/mpeg')
        self.connect.side_effect = [asr, chat, tts]
        self.run.return_value.stdout = PCM
        backend = make_provider('webhost')
        self.assertEqual(backend.tts(backend.chat(backend.asr(PCM))), PCM)
        for call in self.connect.call_args_list:
            self.assertEqual(call.args[:2], (('127.0.0.1', 8123), 15))
        headers, body = request(asr)
        self.assertIn(b'POST /api/speech/asr ', headers)
        self.assertIn(b'Content-Type: audio/wav', headers)
        self.assertIn(b'Authorization: Bearer example', headers)
        with wave.open(io.BytesIO(body), 'rb') as audio:
            self.assertEqual(audio.getparams()[:4], (1, 2, 16000, 32000))
            self.assertEqual(audio.readframes(32000), PCM)
        headers, body = request(chat)
        self.assertIn(b'POST /api/agent/chat ', headers)
        message = json.loads(body)
        self.assertRegex(message.pop('requestId'), r'^[0-9a-f]{32}$')
        self.assertEqual(message, {
            'modelProfileId': 'demo', 'message': '你好', 'sourceKind': 'asr',
        })
        headers, body = request(tts)
        self.assertIn(b'POST /api/speech/tts ', headers)
        self.assertEqual(json.loads(body), {'text': '回答'})
        self.assertEqual(self.run.call_args.kwargs['input'], b'mp3')
        env = self.run.call_args.kwargs['env']
        self.assertNotIn('ORANGEBOT_WEBHOST_TOKEN', env)

    def test_http_errors_fail_once_without_echoing_body(self):
        backend = make_provider('webhost')
        for sock in (
            response({'status': 'accepted', 'reply': 'hidden'}),
            response(b'hidden', status=302),
            response(b'hidden', status=202),
            response(b'hidden', 'text/plain'),
            response(b'hidden'),
            response(b'[]'),
            response(b'x' * 65537),
            response({'status': 'completed', 'reply': 'hidden'}, length=1024),
        ):
            self.connect.reset_mock()
            self.connect.return_value = sock
            with self.assertRaises(ProviderError) as failure:
                backend.chat('问')
            self.assertNotIn('hidden', str(failure.exception))
            self.connect.assert_called_once()
            sock.close.assert_called()

    def test_local_tools_and_ollama(self):
        ollama = response({'done': True, 'message': {'content': '收到'}})
        self.connect.return_value = ollama
        self.run.side_effect = [
            Mock(stdout=' 你好吗\n'.encode()),
            Mock(stdout=b'wav'),
            Mock(stdout=PCM),
        ]
        backend = make_provider('local')
        self.assertEqual(backend.tts(backend.chat(backend.asr(PCM))), PCM)
        self.assertEqual(self.connect.call_args.args[0], ('127.0.0.1', 11434))
        headers, body = request(ollama)
        self.assertIn(b'POST /api/chat ', headers)
        self.assertNotIn(b'Authorization', headers)
        self.assertFalse(json.loads(body)['stream'])
        self.assertEqual(json.loads(body)['messages'][-1]['content'], '你好吗')
        whisper, espeak, ffmpeg = self.run.call_args_list
        self.assertEqual(whisper.args[0][0], 'whisper-cli')
        self.assertTrue(whisper.kwargs['input'].startswith(b'RIFF'))
        self.assertEqual(espeak.args[0][0], 'espeak-ng')
        self.assertEqual(espeak.kwargs['input'], '收到'.encode())
        self.assertEqual(ffmpeg.args[0][0], 'ffmpeg')
        self.assertEqual(ffmpeg.kwargs['input'], b'wav')

    def test_tts_rejects_partial_and_oversized_audio(self):
        for pcm in (b'', b'x', bytes(320002)):
            self.connect.return_value = response(b'mp3', 'audio/mpeg')
            self.run.return_value.stdout = pcm
            with self.assertRaises(ProviderError):
                make_provider('webhost').tts('你好')

    def test_timeouts_do_not_dispatch_other_backends(self):
        self.connect.side_effect = TimeoutError
        with self.assertRaises(ProviderError):
            make_provider('webhost').asr(PCM)
        self.run.side_effect = subprocess.TimeoutExpired('whisper-cli', 15)
        with self.assertRaises(ProviderError):
            make_provider('local').asr(PCM)
        self.connect.assert_called_once()
        self.run.assert_called_once()


@unittest.skipUnless(shutil.which('ffmpeg'), 'ffmpeg not on PATH')
class FFmpegTests(unittest.TestCase):
    def test_resample_and_reject_oversized_clip(self):
        for seconds in (1, 10, 11):
            wav = io.BytesIO()
            with wave.open(wav, 'wb') as stream:
                stream.setsampwidth(2)
                stream.setnchannels(1)
                stream.setframerate(22050)
                stream.writeframes(bytes(22050 * 2 * seconds))
            if seconds > 10:
                with self.assertRaisesRegex(ProviderError, 'oversized'):
                    _decode(wav.getvalue(), 'wav')
            else:
                pcm = _decode(wav.getvalue(), 'wav')
                self.assertEqual(len(pcm), seconds * 32000)
