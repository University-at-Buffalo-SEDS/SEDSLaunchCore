"""Host test configuration.

No test may reach the real OS password store of the machine running it:
every test (and every tool it starts) sees keyring's "fail" backend unless
it deliberately installs a fake one (tests/host/fake_keyring_backend.py).
The LaunchCore preferences file (the "never offer" choices) lives in a temp
directory too.
"""

import pytest


@pytest.fixture(autouse=True)
def _no_real_keyring(monkeypatch, tmp_path_factory):
    monkeypatch.setenv("LAUNCHCORE_CONFIG_DIR", str(tmp_path_factory.mktemp("launchcore-config")))
    monkeypatch.setenv("PYTHON_KEYRING_BACKEND", "keyring.backends.fail.Keyring")
    monkeypatch.delenv("LAUNCHCORE_NO_KEYRING", raising=False)
