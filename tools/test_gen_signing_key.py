import os, subprocess, sys, tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).parent.parent

def run_gen(secrets_dir, header_path):
    env = os.environ.copy()
    result = subprocess.run(
        [sys.executable, str(REPO_ROOT / "tools/gen_signing_key.py"),
         "--secrets-dir", str(secrets_dir),
         "--header-out",  str(header_path)],
        capture_output=True, text=True, env=env
    )
    assert result.returncode == 0, result.stderr
    return result

def test_private_key_created():
    with tempfile.TemporaryDirectory() as d:
        header = Path(d) / "ota_pubkey.h"
        run_gen(d, header)
        pem = Path(d) / "firmware_signing_key.pem"
        assert pem.exists()
        content = pem.read_text()
        assert "BEGIN PRIVATE KEY" in content

def test_header_created():
    with tempfile.TemporaryDirectory() as d:
        header = Path(d) / "ota_pubkey.h"
        run_gen(d, header)
        assert header.exists()
        content = header.read_text()
        assert "kOtaPublicKey" in content
        assert "0x04" in content          # uncompressed point prefix
        assert "[65]" in content

def test_public_key_is_valid_p256_point():
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.hazmat.primitives import serialization
    with tempfile.TemporaryDirectory() as d:
        header = Path(d) / "ota_pubkey.h"
        run_gen(d, header)
        pem = (Path(d) / "firmware_signing_key.pem").read_bytes()
        priv = serialization.load_pem_private_key(pem, password=None)
        pub_bytes = priv.public_key().public_bytes(
            serialization.Encoding.X962,
            serialization.PublicFormat.UncompressedPoint,
        )
        assert len(pub_bytes) == 65
        assert pub_bytes[0] == 0x04
