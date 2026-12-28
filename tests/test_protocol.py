import unittest

from orangebot_voice.protocol import Bridge, CAPTURE, FRAME, MAX_REPLY, Frame, Phase, pack
from orangebot_voice.providers import make_provider


class BridgeTests(unittest.TestCase):
    def setUp(self):
        self.now = 0.0
        self.controls, self.frames, self.inputs, self.logs = [], [], [], []
        self.link = Bridge(lambda: self.now, lambda *args: self.controls.append(args),
                           self.frames.append, lambda *args: self.inputs.append(args),
                           self.logs.append)
        self.clip = bytes(range(256)) * 250
        self.state(Phase.UPLOADING)

    def state(self, phase, offset=0, turn=7):
        self.link.state(turn, phase, offset, 0)

    def upload(self):
        for i in range(0, CAPTURE, FRAME):
            self.link.frame(pack(7, self.clip, i))
            self.assertEqual(self.controls[-1], (7, i + FRAME, False))
        self.assertEqual(self.inputs, [(7, self.clip)])

    def test_offline_round_trip_with_lost_acks_and_duplicates(self):
        self.upload()
        self.link.frame(pack(7, self.clip, CAPTURE - FRAME))
        self.assertEqual(len(self.inputs), 1)
        self.assertEqual(self.controls[-1], (7, CAPTURE, False))
        backend = make_provider()
        pcm = backend.tts(backend.chat(backend.asr(self.inputs[0][1])))
        self.link.result(7, pcm)
        self.now += 0.11
        self.link.tick()
        self.assertEqual(self.frames.pop(), self.frames[0])
        for i in range(0, len(pcm), FRAME):
            self.assertEqual(self.frames[-1], pack(7, pcm, i))
            self.state(Phase.RECEIVING, i + FRAME)
            self.state(Phase.RECEIVING, i + FRAME)
        self.assertEqual(len(self.frames), 40)
        self.assertEqual(b''.join(f.pcm for f in self.frames), pcm)
        self.state(Phase.DONE, len(pcm))
        self.assertEqual(self.link.stage, 'idle')
        self.state(Phase.UPLOADING)
        self.assertFalse(self.link.turn)
        self.assertIn('completed reply_bytes=16000', self.logs[-1])

    def test_wrong_turn_reordered_and_malformed(self):
        self.link.frame(pack(6, self.clip, 0))
        self.assertFalse(self.controls)
        self.link.frame(pack(7, self.clip, FRAME))
        self.assertEqual(self.controls[-1], (7, 0, False))
        self.link.frame(Frame(7, 0, 12, bytes(FRAME)))
        self.assertEqual(self.controls[-1], (7, 0, True))
        self.assertFalse(self.inputs)

    def test_cancel_and_late_response(self):
        self.upload()
        self.link.cancel()
        self.state(Phase.UPLOADING, turn=8)
        self.link.result(7, b'xx')
        self.assertEqual(self.link.turn, 8)
        self.assertFalse(self.frames)
        self.state(Phase.FAILED, turn=8)
        self.assertFalse(self.link.turn)

    def test_partial_last_frame_and_lost_playing_ack(self):
        self.upload()
        self.link.result(7, b'a' * 402)
        self.state(Phase.RECEIVING, 800)
        self.assertEqual(len(self.frames), 1)
        self.state(Phase.RECEIVING, 400)
        self.assertEqual(self.frames[-1].pcm, b'aa' + bytes(398))
        self.state(Phase.DONE, 402)
        self.assertFalse(self.link.turn)

    def test_bad_tts_length(self):
        for audio in (b'', b'odd', bytes(MAX_REPLY + 2)):
            with self.subTest(length=len(audio)):
                self.setUp()
                self.upload()
                self.link.result(7, audio)
                self.assertEqual(self.controls[-1], (7, 0, True))
                self.assertFalse(self.frames)

    def test_offline_and_no_progress(self):
        self.now = 4.1
        self.link.tick()
        self.assertFalse(self.link.turn)
        self.assertFalse(self.link.online())
        self.state(Phase.UPLOADING, turn=8)
        self.now += 6.1
        self.state(Phase.UPLOADING, turn=8)
        self.link.tick()
        self.assertFalse(self.link.turn)
        self.assertIn('timeout during upload', self.logs[-1])

    def test_long_inference_keeps_deadline(self):
        self.upload()
        self.now = 86
        self.state(Phase.WAITING)
        self.link.tick()
        self.link.result(7, bytes(2))
        self.assertFalse(self.frames)
        self.assertIn('timeout during inference', self.logs[-1])

    def test_new_press_after_lost_terminal_state_supersedes_old_turn(self):
        self.upload()
        self.state(Phase.RECORDING, turn=8)
        self.link.result(7, bytes(8))
        self.state(Phase.UPLOADING, turn=7)
        self.assertEqual(self.link.turn, 8)
        self.assertFalse(self.frames)
        self.link.frame(pack(8, self.clip, 0))
        self.assertEqual(self.controls[-1], (8, FRAME, False))

    def test_device_restart_invalidates_pending_reply(self):
        self.upload()
        self.state(Phase.IDLE, turn=0)
        self.link.result(7, bytes(8))
        self.assertFalse(self.link.turn)
        self.assertFalse(self.frames)
