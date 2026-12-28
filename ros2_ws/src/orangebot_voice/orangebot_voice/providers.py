"""Run these synchronous speech adapters outside ROS callbacks."""

from http.client import HTTPConnection, HTTPException
import io
import json
import math
import os
import re
import struct
import subprocess
import uuid
import wave


class ProviderError(RuntimeError):
    """Errors safe to report without exposing audio, text or credentials."""


def _text(value: object) -> str:
    if not isinstance(value, str) or not value.strip() or '\0' in value:
        raise ProviderError('invalid text')
    try:
        # The WebHost limit uses .NET String.Length (UTF-16 code units).
        if len(value.encode('utf-16-le')) > 2000:
            raise ProviderError('text too long')
    except UnicodeError:
        raise ProviderError('invalid Unicode') from None
    return value.strip()


def _wav(pcm: bytes) -> bytes:
    if not isinstance(pcm, bytes) or len(pcm) != 64000:
        raise ProviderError('expected 2 seconds of mono PCM16 at 16 kHz')
    buf = io.BytesIO()
    with wave.open(buf, 'wb') as output:
        output.setnchannels(1)
        output.setsampwidth(2)
        output.setframerate(16000)
        output.writeframes(pcm)
    return buf.getvalue()


def _run(args: list[str], data: bytes, timeout: int) -> bytes:
    # Never put speech text on the command line or inherit WebHost credentials.
    env = {
        k: v for k, v in os.environ.items() if not k.startswith('ORANGEBOT_')
    }
    try:
        result = subprocess.run(
            args, input=data, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, check=True, timeout=timeout, env=env,
        )
    except (OSError, subprocess.SubprocessError):
        raise ProviderError(f'{args[0]} failed or timed out') from None
    return result.stdout


def _decode(audio: bytes, fmt: str) -> bytes:
    # Decode slightly past 10 s so we can reject oversized clips intact.
    pcm = _run([
        'ffmpeg', '-nostdin', '-v', 'error', '-protocol_whitelist', 'pipe',
        '-f', fmt, '-i', 'pipe:0', '-t', '10.1', '-vn', '-ac', '1',
        '-ar', '16000', '-f', 's16le', 'pipe:1',
    ], audio, 5)
    if not pcm or len(pcm) % 2 or len(pcm) > 320000:
        raise ProviderError('empty, misaligned or oversized TTS audio')
    return pcm


def _post(port: int, path: str, payload: dict | bytes, token='') -> bytes:
    # Direct numeric loopback, no environment proxy, redirects or retries.
    headers = {'Content-Type': 'audio/wav'}
    if isinstance(payload, dict):
        headers['Content-Type'] = 'application/json'
        payload = json.dumps(payload).encode('utf-8')
    if token:
        headers['Authorization'] = 'Bearer ' + token
    mp3 = path == '/api/speech/tts'
    mime = 'audio/mpeg' if mp3 else 'application/json'
    limit = 1024 * 1024 if mp3 else 64 * 1024
    conn = HTTPConnection('127.0.0.1', port, timeout=15)
    try:
        conn.request('POST', path, payload, headers)
        with conn.getresponse() as reply:
            if reply.status != 200:
                raise ProviderError(f'provider returned HTTP {reply.status}')
            if reply.headers.get_content_type() != mime:
                raise ProviderError('unexpected provider content type')
            data = reply.read(limit + 1)
            if not data or len(data) > limit or reply.length:
                raise ProviderError('invalid provider response size')
        return data
    except (OSError, HTTPException, ValueError):
        raise ProviderError('provider request failed') from None
    finally:
        conn.close()


def _json(port: int, path: str, payload: dict | bytes, token='') -> dict:
    try:
        body = json.loads(_post(port, path, payload, token))
    except (ValueError, RecursionError):
        raise ProviderError('invalid provider JSON') from None
    if not isinstance(body, dict):
        raise ProviderError('expected JSON object')
    return body


class _Mock:
    def asr(self, pcm: bytes) -> str:
        _wav(pcm)
        return '你好，橙子。'

    def chat(self, text: str) -> str:
        _text(text)
        return '你好，语音链路测试成功。'

    def tts(self, text: str) -> bytes:
        _text(text)
        # 500 ms diagnostic signal with 5 ms fades. No model or speaker.
        samples = (
            round(6000 * math.sin(math.tau * 500 * i / 16000)
                  * min(i, 7999 - i, 80) / 80)
            for i in range(8000)
        )
        return struct.pack('<8000h', *samples)


class _Local:
    def __init__(self):
        self.model = os.environ.get('ORANGEBOT_WHISPER_MODEL', '')
        if not os.path.isfile(self.model):
            raise ProviderError('set ORANGEBOT_WHISPER_MODEL to a local file')

    def asr(self, pcm: bytes) -> str:
        # An explicit basename keeps the transcript callback active with
        # stdin on recent whisper.cpp. No file output format is requested.
        output = _run([
            'whisper-cli', '-m', self.model, '-l', 'zh', '-nt', '-np',
            '-f', '-', '-of', 'unused',
        ], _wav(pcm), 15)
        try:
            return _text(output.decode('utf-8').strip())
        except UnicodeError:
            raise ProviderError('invalid whisper-cli output') from None

    def chat(self, text: str) -> str:
        reply = _json(11434, '/api/chat', {
            'model': 'qwen2.5:0.5b',
            'messages': [
                {'role': 'system', 'content': '用一句话回答，限二十个汉字，适合朗读。'},
                {'role': 'user', 'content': _text(text)},
            ],
            'stream': False,
            'options': {'num_predict': 64, 'temperature': 0},
        })
        message = reply.get('message')
        if (reply.get('done') is not True
                or reply.get('done_reason') == 'length'
                or not isinstance(message, dict)):
            raise ProviderError('incomplete local model result')
        return _text(message.get('content'))

    def tts(self, text: str) -> bytes:
        data = _run([
            'espeak-ng', '--stdin', '--stdout', '-b', '1', '-v', 'cmn',
        ], _text(text).encode('utf-8'), 15)
        return _decode(data, 'wav')


class _WebHost:
    def __init__(self):
        if os.environ.get('ORANGEBOT_ALLOW_WEBHOST') != '1':
            raise ProviderError('WebHost disabled, may invoke paid services')
        url = os.environ.get('ORANGEBOT_WEBHOST_URL', '')
        match = re.fullmatch(r'http://127\.0\.0\.1:([1-9][0-9]{0,4})/?', url)
        if not match or int(match[1]) > 65535:
            raise ProviderError('expected http://127.0.0.1:<port> for WebHost')
        self.port = int(match[1])
        self.token = os.environ.get('ORANGEBOT_WEBHOST_TOKEN', '')
        self.profile = os.environ.get('ORANGEBOT_MODEL_PROFILE', '')
        if len(self.profile.encode('utf-16-le')) > 200:
            raise ProviderError('model profile ID too long')
        if not re.fullmatch(r'[!-~]{0,4096}', self.token):
            raise ProviderError('invalid WebHost token')

    def asr(self, pcm: bytes) -> str:
        reply = _json(self.port, '/api/speech/asr', _wav(pcm), self.token)
        return _text(reply.get('text'))

    def chat(self, text: str) -> str:
        reply = _json(self.port, '/api/agent/chat', {
            'modelProfileId': self.profile,
            'message': _text(text),
            'requestId': uuid.uuid4().hex,
            'sourceKind': 'asr',
        }, self.token)
        if reply.get('status') != 'completed':
            raise ProviderError('incomplete WebHost result')
        return _text(reply.get('speechText') or reply.get('reply'))

    def tts(self, text: str) -> bytes:
        audio = _post(
            self.port, '/api/speech/tts', {'text': _text(text)}, self.token,
        )
        return _decode(audio, 'mp3')


def make_provider(mode: str = 'mock') -> _Mock | _Local | _WebHost:
    """Select one backend explicitly. Never fall back to a paid service."""
    if mode == 'mock':
        return _Mock()
    if mode == 'local':
        return _Local()
    if mode == 'webhost':
        return _WebHost()
    raise ProviderError('unknown voice provider')
