"""Test fixtures for the E2E suite.

Every fixture is a context manager so teardown (killing the player,
removing the source) always runs even when a test asserts and fails.
Follows the fixture pattern from e2e-testing-patterns.
"""
import os
import signal
import subprocess
import time

from . import pipewire as pw

# Distinct playable app names, produced by different binaries so the
# enumeration sees separate application.name entries.
PLAYERS = {
    # app name as seen by PipeWire -> [binary, args prefix]
    "pw-play": ["pw-play", []],
    "paplay": ["paplay", ["--stream-name=paplay"]],
}


def make_tone(path, freq, seconds=30, sr=48000):
    """Generate a WAV tone (idempotent)."""
    if os.path.exists(path):
        return path
    subprocess.run(
        ["ffmpeg", "-y", "-f", "lavfi",
         "-i", f"sine=frequency={freq}:duration={seconds}",
         "-ar", str(sr), "-ac", "2", path],
        capture_output=True, text=True, timeout=60,
    )
    return path


class ToneApp:
    """A deterministic audio app: launches pw-play/paplay on a tone WAV.

    Yields the app name (as the plugin sees it). On exit the player is
    killed and we wait for its node to disappear (teardown is verified).
    """

    def __init__(self, app_name="pw-play", freq=440, seconds=30):
        assert app_name in PLAYERS, f"unknown player {app_name}"
        self.app_name = app_name
        binary, prefix = PLAYERS[app_name]
        self.path = make_tone(f"/tmp/e2e-{app_name}-{freq}.wav", freq, seconds)
        self._cmd = [binary, *prefix, self.path]
        self._proc = None

    def __enter__(self):
        self._proc = subprocess.Popen(
            self._cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        # Deterministic wait: the node must exist and be running.
        pw.wait_app_running(self.app_name, timeout=15)
        return self.app_name

    def __exit__(self, exc_type, exc, tb):
        if self._proc:
            try:
                os.killpg(os.getpgid(self._proc.pid), signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                self._proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                os.killpg(os.getpgid(self._proc.pid), signal.SIGKILL)
                self._proc.wait(timeout=5)
        # Teardown verified: the node must disappear.
        pw.wait_app_gone(self.app_name, timeout=15)


class CaptureSource:
    """An App Audio Capture OBS input with deterministic teardown.

    On exit the input is removed from OBS (not just the links), so tests
    are independent and leave no sources behind.
    """

    def __init__(self, client, name="E2E Capture", target=""):
        self.client = client
        self.name = name
        self.target = target
        self._created = False

    async def __aenter__(self):
        self._created = True
        # Put the input in the current program scene so its audio enters
        # the mixer chain (CreateInput requires sceneName).
        scene = (await self.client.request("GetCurrentProgramScene")).get(
            "currentProgramSceneName"
        )
        await self.client.request(
            "CreateInput",
            inputName=self.name,
            inputKind="app_audio_capture_pipewire",
            inputSettings={"target": self.target},
            sceneName=scene,
        )
        return self.name

    async def __aexit__(self, exc_type, exc, tb):
        if self._created:
            try:
                await self.client.request("RemoveInput", inputName=self.name)
            except RuntimeError:
                pass
            pw.wait_obs_sink_gone(f"OBS: {self.name}", timeout=15)
