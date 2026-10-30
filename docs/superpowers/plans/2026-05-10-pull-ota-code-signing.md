# Pull-Based OTA with ECDSA Firmware Signing

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Enable deployed DoorCounter devices to autonomously poll the server for firmware updates, download the binary over plain HTTP, verify an ECDSA P-256 signature before flashing, and reboot — with no physical access required.

**Architecture:** The server stores a signed firmware binary + version manifest at `server/firmware/`. Devices poll `GET /ota/check` (HMAC-authed, same scheme as existing endpoints) every 6 hours. On a newer version: device streams the binary into the ESP-IDF OTA partition, computing SHA-256 on-the-fly, then verifies the ECDSA P-256 signature using the public key embedded at build time via mbedtls. Only a valid signature triggers `esp_ota_set_boot_partition` + `esp_restart()`. The signing private key never leaves the developer machine; it is gitignored. The public key is committed as a C header.

**Security without HTTPS:** ECDSA signature covers `SHA-256(firmware_binary)`. A network attacker can block or replay (DoS), but cannot push modified or unsigned firmware — the device will reject it and stay on the current partition. Version monotonicity (device won't apply version ≤ current) limits replay to the same binary.

**Tech Stack:** Python `cryptography` lib (signing tools), FastAPI (server endpoints), `esp_ota_*` + mbedtls ECDSA (firmware), ArduinoJson 7 (already in `lib_deps`), PlatformIO Unity (native firmware unit tests), pytest (server tests).

---

## File Map

**New files:**
| Path | Responsibility |
|------|---------------|
| `firmware/include/version.h` | `FW_VERSION` string constant |
| `firmware/lib/ota_updater/ota_updater.h` | Public OTA API |
| `firmware/lib/ota_updater/ota_updater.cpp` | Poll, download, verify, flash |
| `firmware/lib/ota_updater/ota_pubkey.h` | Generated ECDSA P-256 public key (65-byte C array) |
| `firmware/test/test_ota/test_version.cpp` | Native unit test: version comparison |
| `firmware/test/test_ota/test_sig_verify.cpp` | Native unit test: ECDSA P-256 verify |
| `server/ota_endpoint.py` | FastAPI OTA routes (`/ota/check`, `/ota/firmware`) |
| `server/test_ota_endpoint.py` | pytest tests for OTA endpoints |
| `tools/gen_signing_key.py` | Generate keypair + write `ota_pubkey.h` |
| `tools/sign_firmware.py` | Sign firmware.bin → raw 64-byte r‖s `.sig` file |
| `tools/deploy_firmware.py` | Sign + stage binary+manifest for server |
| `tools/test_sign_firmware.py` | pytest tests for signing tools |

**Modified files:**
| Path | Change |
|------|--------|
| `firmware/src/main.cpp` | Add `ota_updater_init()` in `setup()`, spawn `ota_task` |
| `firmware/platformio.ini` | Add `[env:native]` for unit tests |
| `.gitignore` | Add `secrets/`, `server/firmware/` |
| `server/main.py` (or equivalent app file) | Register `ota_endpoint.router` |

---

## Task 1: Firmware Version Constant

**Files:**
- Create: `firmware/include/version.h`
- Modify: `firmware/src/main.cpp`

- [ ] **Step 1: Create version header**

```cpp
// firmware/include/version.h
#pragma once
#define FW_VERSION "1.0.0"
```

- [ ] **Step 2: Include in main.cpp**

Add near the top of `firmware/src/main.cpp` with the other includes:

```cpp
#include "version.h"
```

- [ ] **Step 3: Verify it compiles**

```bash
cd firmware && pio run -e timercam 2>&1 | tail -5
```
Expected: `SUCCESS` with no errors.

- [ ] **Step 4: Commit**

```bash
git add firmware/include/version.h firmware/src/main.cpp
git commit -m "feat(firmware): add FW_VERSION constant"
```

---

## Task 2: Key Generation Tool + Public Key C Header

**Files:**
- Create: `tools/gen_signing_key.py`
- Create: `tools/test_gen_signing_key.py`

The tool generates an ECDSA P-256 keypair. Private key goes to `secrets/firmware_signing_key.pem` (gitignored). Public key is written as a 65-byte uncompressed-point C array to `firmware/lib/ota_updater/ota_pubkey.h`.

Requires: `pip install cryptography`

- [ ] **Step 1: Write the failing tests**

```python
# tools/test_gen_signing_key.py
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
```

- [ ] **Step 2: Run tests — expect FAIL (file doesn't exist yet)**

```bash
cd /home/peter/Projects/DoorCounter
python -m pytest tools/test_gen_signing_key.py -v 2>&1 | tail -10
```
Expected: `ERROR` collecting (module not found).

- [ ] **Step 3: Implement `tools/gen_signing_key.py`**

```python
#!/usr/bin/env python3
"""Generate ECDSA P-256 signing keypair for OTA firmware verification."""
import argparse
import os
from pathlib import Path

from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives import serialization


def generate(secrets_dir: Path, header_out: Path) -> None:
    secrets_dir.mkdir(parents=True, exist_ok=True)

    key = ec.generate_private_key(ec.SECP256R1())

    pem = key.private_bytes(
        encoding=serialization.Encoding.PEM,
        format=serialization.PrivateFormat.PKCS8,
        encryption_algorithm=serialization.NoEncryption(),
    )
    key_path = secrets_dir / "firmware_signing_key.pem"
    key_path.write_bytes(pem)
    key_path.chmod(0o600)

    pub_bytes = key.public_key().public_bytes(
        encoding=serialization.Encoding.X962,
        format=serialization.PublicFormat.UncompressedPoint,
    )
    assert len(pub_bytes) == 65 and pub_bytes[0] == 0x04

    hex_values = ", ".join(f"0x{b:02x}" for b in pub_bytes)
    header = (
        "#pragma once\n"
        "// Auto-generated by tools/gen_signing_key.py — DO NOT EDIT\n"
        "// ECDSA P-256 public key, uncompressed X9.62 (04 || X || Y)\n"
        f"static const uint8_t kOtaPublicKey[65] = {{{hex_values}}};\n"
    )
    header_out.parent.mkdir(parents=True, exist_ok=True)
    header_out.write_text(header)

    print(f"Private key → {key_path}")
    print(f"Public key header → {header_out}")


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--secrets-dir", default="secrets",
                   help="Directory for private key (default: secrets/)")
    p.add_argument("--header-out",
                   default="firmware/lib/ota_updater/ota_pubkey.h",
                   help="Path to write the C header")
    args = p.parse_args()
    generate(Path(args.secrets_dir), Path(args.header_out))


if __name__ == "__main__":
    main()
```

- [ ] **Step 4: Run tests — expect PASS**

```bash
python -m pytest tools/test_gen_signing_key.py -v
```
Expected: 3 tests PASSED.

- [ ] **Step 5: Add `secrets/` to `.gitignore`**

Add to `.gitignore`:
```
secrets/
server/firmware/
```

- [ ] **Step 6: Generate the actual signing key**

```bash
python tools/gen_signing_key.py \
  --secrets-dir secrets \
  --header-out firmware/lib/ota_updater/ota_pubkey.h
```

Expected output:
```
Private key → secrets/firmware_signing_key.pem
Public key header → firmware/lib/ota_updater/ota_pubkey.h
```

- [ ] **Step 7: Commit**

```bash
git add firmware/lib/ota_updater/ota_pubkey.h tools/gen_signing_key.py tools/test_gen_signing_key.py .gitignore
git commit -m "feat(tools): add ECDSA P-256 key generation tool and public key header"
```

---

## Task 3: Firmware Signing Tool + Tests

**Files:**
- Create: `tools/sign_firmware.py`
- Create: `tools/test_sign_firmware.py`

Produces a raw 64-byte r‖s signature file (`.sig`) alongside the binary. The signature covers `SHA-256(firmware_bytes)`.

- [ ] **Step 1: Write the failing tests**

```python
# tools/test_sign_firmware.py
import os, sys, tempfile
from pathlib import Path

import pytest
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature

REPO_ROOT = Path(__file__).parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
from sign_firmware import sign_firmware, load_private_key


@pytest.fixture()
def keypair(tmp_path):
    key = ec.generate_private_key(ec.SECP256R1())
    pem_path = tmp_path / "key.pem"
    pem_path.write_bytes(key.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption(),
    ))
    return key, pem_path


def test_signature_is_64_bytes(keypair, tmp_path):
    key, key_path = keypair
    firmware = tmp_path / "fw.bin"
    firmware.write_bytes(b"fake firmware data" * 100)
    sig = sign_firmware(firmware, key_path)
    assert len(sig) == 64


def test_signature_verifies(keypair, tmp_path):
    key, key_path = keypair
    data = b"test firmware payload"
    firmware = tmp_path / "fw.bin"
    firmware.write_bytes(data)
    sig_raw = sign_firmware(firmware, key_path)

    # Convert raw r||s back to DER for cryptography lib verify
    r = int.from_bytes(sig_raw[:32], 'big')
    s = int.from_bytes(sig_raw[32:], 'big')
    from cryptography.hazmat.primitives.asymmetric.utils import encode_dss_signature
    sig_der = encode_dss_signature(r, s)

    key.public_key().verify(sig_der, data, ec.ECDSA(hashes.SHA256()))


def test_wrong_key_fails_verification(keypair, tmp_path):
    key, key_path = keypair
    firmware = tmp_path / "fw.bin"
    firmware.write_bytes(b"firmware")
    sig_raw = sign_firmware(firmware, key_path)

    other_key = ec.generate_private_key(ec.SECP256R1())
    r = int.from_bytes(sig_raw[:32], 'big')
    s = int.from_bytes(sig_raw[32:], 'big')
    from cryptography.hazmat.primitives.asymmetric.utils import encode_dss_signature
    sig_der = encode_dss_signature(r, s)

    with pytest.raises(Exception):
        other_key.public_key().verify(sig_der, b"firmware", ec.ECDSA(hashes.SHA256()))
```

- [ ] **Step 2: Run tests — expect FAIL**

```bash
python -m pytest tools/test_sign_firmware.py -v 2>&1 | tail -5
```
Expected: ImportError (module doesn't exist).

- [ ] **Step 3: Implement `tools/sign_firmware.py`**

```python
#!/usr/bin/env python3
"""Sign a firmware binary with ECDSA P-256. Outputs a raw 64-byte r||s .sig file."""
import argparse
from pathlib import Path

from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature


def load_private_key(key_path: Path) -> ec.EllipticCurvePrivateKey:
    return serialization.load_pem_private_key(key_path.read_bytes(), password=None)


def sign_firmware(firmware_path: Path, key_path: Path) -> bytes:
    key = load_private_key(key_path)
    data = firmware_path.read_bytes()
    sig_der = key.sign(data, ec.ECDSA(hashes.SHA256()))
    r, s = decode_dss_signature(sig_der)
    return r.to_bytes(32, 'big') + s.to_bytes(32, 'big')


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("firmware", help="Path to firmware .bin")
    p.add_argument("--key", default="secrets/firmware_signing_key.pem",
                   help="Path to PEM private key")
    p.add_argument("--out", help="Output .sig path (default: firmware.bin.sig)")
    args = p.parse_args()

    firmware = Path(args.firmware)
    key_path = Path(args.key)
    out_path = Path(args.out) if args.out else firmware.with_suffix(".bin.sig")

    sig = sign_firmware(firmware, key_path)
    out_path.write_bytes(sig)
    print(f"Signed {firmware.name} → {out_path} ({len(sig)} bytes)")


if __name__ == "__main__":
    main()
```

- [ ] **Step 4: Run tests — expect PASS**

```bash
python -m pytest tools/test_sign_firmware.py -v
```
Expected: 3 tests PASSED.

- [ ] **Step 5: Commit**

```bash
git add tools/sign_firmware.py tools/test_sign_firmware.py
git commit -m "feat(tools): add ECDSA P-256 firmware signing tool"
```

---

## Task 4: Server OTA Endpoints + Tests

**Files:**
- Create: `server/ota_endpoint.py`
- Create: `server/test_ota_endpoint.py`
- Modify: server main app file (register router)

The server stores firmware artifacts under `server/firmware/`:
- `current.bin` — the binary to serve
- `current.sig` — raw 64-byte r‖s signature
- `manifest.json` — `{"version": "X.Y.Z", "size": N, "sha256": "hex..."}`

The `/ota/check` endpoint uses the same `verify_device_hmac` dependency as the camera endpoint. The `/ota/firmware` endpoint streams `current.bin`.

- [ ] **Step 1: Create `server/firmware/` directory and add a placeholder manifest**

```bash
mkdir -p server/firmware
echo '{"version": "0.0.0", "size": 0, "sha256": ""}' > server/firmware/manifest.json
```

- [ ] **Step 2: Write the failing tests**

```python
# server/test_ota_endpoint.py
import base64, hashlib, json
from pathlib import Path
from unittest.mock import patch

import pytest
from fastapi.testclient import TestClient

# Adjust this import to match how other server tests import the app
# e.g. from server.ota_endpoint import router, ota_check_impl, ota_firmware_impl
from server.ota_endpoint import ota_check_impl, ota_firmware_impl

FIRMWARE_DIR = Path(__file__).parent / "firmware"


@pytest.fixture(autouse=True)
def clean_firmware_dir(tmp_path, monkeypatch):
    import server.ota_endpoint as mod
    monkeypatch.setattr(mod, "FIRMWARE_DIR", tmp_path)
    yield tmp_path


def write_firmware(firmware_dir: Path, version: str, data: bytes = b"fake_fw") -> None:
    sig = bytes(64)  # zero sig (not validated server-side)
    manifest = {
        "version": version,
        "size": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
    }
    (firmware_dir / "current.bin").write_bytes(data)
    (firmware_dir / "current.sig").write_bytes(sig)
    (firmware_dir / "manifest.json").write_text(json.dumps(manifest))


def test_check_no_update_same_version(tmp_path):
    write_firmware(tmp_path, "1.0.0")
    result = ota_check_impl(current_version="1.0.0", firmware_dir=tmp_path)
    assert result["update"] is False


def test_check_no_update_newer_local(tmp_path):
    write_firmware(tmp_path, "1.0.0")
    result = ota_check_impl(current_version="1.1.0", firmware_dir=tmp_path)
    assert result["update"] is False


def test_check_update_available(tmp_path):
    write_firmware(tmp_path, "1.1.0", data=b"new firmware")
    result = ota_check_impl(current_version="1.0.0", firmware_dir=tmp_path)
    assert result["update"] is True
    assert result["version"] == "1.1.0"
    assert result["size"] == len(b"new firmware")
    assert "sha256" in result
    assert "sig_b64" in result
    sig_bytes = base64.b64decode(result["sig_b64"])
    assert len(sig_bytes) == 64


def test_check_no_manifest(tmp_path):
    result = ota_check_impl(current_version="1.0.0", firmware_dir=tmp_path)
    assert result["update"] is False


def test_firmware_endpoint_returns_binary(tmp_path):
    fw_data = b"firmware binary content"
    write_firmware(tmp_path, "1.1.0", data=fw_data)
    content = ota_firmware_impl(firmware_dir=tmp_path)
    assert content == fw_data


def test_firmware_endpoint_missing_raises(tmp_path):
    import server.ota_endpoint as mod
    with pytest.raises(mod.FirmwareNotFoundError):
        ota_firmware_impl(firmware_dir=tmp_path)
```

- [ ] **Step 3: Run tests — expect FAIL**

```bash
cd /home/peter/Projects/DoorCounter
python -m pytest server/test_ota_endpoint.py -v 2>&1 | tail -10
```
Expected: ImportError (module doesn't exist).

- [ ] **Step 4: Implement `server/ota_endpoint.py`**

```python
# server/ota_endpoint.py
"""
OTA firmware update endpoints.
Add to server main app:
    from server.ota_endpoint import router as ota_router
    app.include_router(ota_router)
"""
import base64
import json
import hashlib
from pathlib import Path

from fastapi import APIRouter, Depends
from fastapi.responses import FileResponse

# Adjust import to match how verify_device_hmac is exposed in your app
# from .main import verify_device_hmac

FIRMWARE_DIR = Path(__file__).parent / "firmware"

router = APIRouter(prefix="/ota", tags=["ota"])


class FirmwareNotFoundError(Exception):
    pass


def _parse_version(v: str) -> tuple:
    try:
        parts = v.strip().split(".")
        return tuple(int(x) for x in parts)
    except (ValueError, AttributeError):
        return (0, 0, 0)


def ota_check_impl(current_version: str, firmware_dir: Path = FIRMWARE_DIR) -> dict:
    manifest_path = firmware_dir / "manifest.json"
    if not manifest_path.exists():
        return {"update": False}

    manifest = json.loads(manifest_path.read_text())
    if _parse_version(manifest["version"]) <= _parse_version(current_version):
        return {"update": False}

    sig_path = firmware_dir / "current.sig"
    sig_b64 = base64.b64encode(sig_path.read_bytes()).decode()

    return {
        "update": True,
        "version": manifest["version"],
        "size": manifest["size"],
        "sha256": manifest["sha256"],
        "sig_b64": sig_b64,
    }


def ota_firmware_impl(firmware_dir: Path = FIRMWARE_DIR) -> bytes:
    bin_path = firmware_dir / "current.bin"
    if not bin_path.exists():
        raise FirmwareNotFoundError("No firmware staged")
    return bin_path.read_bytes()


# FastAPI route handlers — wire verify_device_hmac when integrating into app:
@router.get("/check")
async def ota_check(
    version: str,
    # device_id: str = Depends(verify_device_hmac),  # uncomment when wiring into app
):
    return ota_check_impl(current_version=version)


@router.get("/firmware")
async def ota_firmware(
    # device_id: str = Depends(verify_device_hmac),  # uncomment when wiring into app
):
    try:
        data = ota_firmware_impl()
    except FirmwareNotFoundError:
        from fastapi import HTTPException
        raise HTTPException(status_code=404, detail="No firmware available")
    return FileResponse(FIRMWARE_DIR / "current.bin", media_type="application/octet-stream")
```

- [ ] **Step 5: Run tests — expect PASS**

```bash
python -m pytest server/test_ota_endpoint.py -v
```
Expected: 6 tests PASSED.

- [ ] **Step 6: Register router in server main app**

Find the server's main FastAPI app file (likely `server/main.py` — check the file that calls `FastAPI()` and includes other routes). Add:

```python
from server.ota_endpoint import router as ota_router
app.include_router(ota_router)
```

Also uncomment the `verify_device_hmac` dependency on both route handlers in `ota_endpoint.py` once you've confirmed the import path.

- [ ] **Step 7: Commit**

```bash
git add server/ota_endpoint.py server/test_ota_endpoint.py server/firmware/manifest.json
git commit -m "feat(server): add OTA check and firmware download endpoints"
```

---

## Task 5: Deploy Tool

**Files:**
- Create: `tools/deploy_firmware.py`
- Create: `tools/test_deploy_firmware.py`

Signs the binary, writes `current.bin`, `current.sig`, and `manifest.json` to the server's firmware directory.

- [ ] **Step 1: Write the failing tests**

```python
# tools/test_deploy_firmware.py
import json, hashlib, sys
from pathlib import Path
import pytest

REPO_ROOT = Path(__file__).parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))

from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives import serialization

from deploy_firmware import deploy


@pytest.fixture()
def key_pem(tmp_path):
    key = ec.generate_private_key(ec.SECP256R1())
    pem_path = tmp_path / "key.pem"
    pem_path.write_bytes(key.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption(),
    ))
    return pem_path


def test_deploy_writes_all_artifacts(tmp_path, key_pem):
    firmware = tmp_path / "firmware.bin"
    firmware.write_bytes(b"fake firmware" * 200)
    out_dir = tmp_path / "server_firmware"

    deploy(firmware_path=firmware, key_path=key_pem,
           version="1.2.3", output_dir=out_dir)

    assert (out_dir / "current.bin").exists()
    assert (out_dir / "current.sig").exists()
    assert (out_dir / "manifest.json").exists()


def test_manifest_contents(tmp_path, key_pem):
    data = b"firmware payload"
    firmware = tmp_path / "fw.bin"
    firmware.write_bytes(data)
    out_dir = tmp_path / "out"

    deploy(firmware_path=firmware, key_path=key_pem,
           version="2.0.1", output_dir=out_dir)

    manifest = json.loads((out_dir / "manifest.json").read_text())
    assert manifest["version"] == "2.0.1"
    assert manifest["size"] == len(data)
    assert manifest["sha256"] == hashlib.sha256(data).hexdigest()


def test_signature_is_64_bytes(tmp_path, key_pem):
    firmware = tmp_path / "fw.bin"
    firmware.write_bytes(b"fw")
    out_dir = tmp_path / "out"

    deploy(firmware_path=firmware, key_path=key_pem,
           version="1.0.0", output_dir=out_dir)

    sig = (out_dir / "current.sig").read_bytes()
    assert len(sig) == 64
```

- [ ] **Step 2: Run tests — expect FAIL**

```bash
python -m pytest tools/test_deploy_firmware.py -v 2>&1 | tail -5
```
Expected: ImportError.

- [ ] **Step 3: Implement `tools/deploy_firmware.py`**

```python
#!/usr/bin/env python3
"""Sign firmware and stage it for the server OTA endpoint."""
import argparse, hashlib, json
from pathlib import Path

from sign_firmware import sign_firmware


def deploy(firmware_path: Path, key_path: Path,
           version: str, output_dir: Path) -> None:
    output_dir.mkdir(parents=True, exist_ok=True)

    data = firmware_path.read_bytes()
    sig  = sign_firmware(firmware_path, key_path)

    (output_dir / "current.bin").write_bytes(data)
    (output_dir / "current.sig").write_bytes(sig)
    (output_dir / "manifest.json").write_text(json.dumps({
        "version": version,
        "size":    len(data),
        "sha256":  hashlib.sha256(data).hexdigest(),
    }, indent=2))

    print(f"Deployed {firmware_path.name} v{version} → {output_dir}/")


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("firmware",  help="Path to .bin")
    p.add_argument("version",   help="Version string, e.g. 1.2.3")
    p.add_argument("--key",     default="secrets/firmware_signing_key.pem")
    p.add_argument("--out-dir", default="server/firmware")
    args = p.parse_args()
    deploy(
        firmware_path=Path(args.firmware),
        key_path=Path(args.key),
        version=args.version,
        output_dir=Path(args.out_dir),
    )


if __name__ == "__main__":
    main()
```

- [ ] **Step 4: Run tests — expect PASS**

```bash
python -m pytest tools/test_deploy_firmware.py -v
```
Expected: 3 tests PASSED.

- [ ] **Step 5: Commit**

```bash
git add tools/deploy_firmware.py tools/test_deploy_firmware.py
git commit -m "feat(tools): add firmware deploy tool (sign + stage for server)"
```

---

## Task 6: Firmware OTA Library — Version Comparison (Native Tests)

**Files:**
- Create: `firmware/lib/ota_updater/ota_updater.h`
- Create: `firmware/lib/ota_updater/ota_updater.cpp` (version compare only)
- Create: `firmware/test/test_ota/test_version.cpp`
- Modify: `firmware/platformio.ini` (add native env)

- [ ] **Step 1: Add native test environment to `platformio.ini`**

Append to `firmware/platformio.ini`:

```ini
[env:native]
platform = native
test_framework = unity
lib_extra_dirs = lib
lib_deps =
    bblanchon/ArduinoJson@^7.0.0
    ARMmbed/mbedtls@^2.28
build_flags = -DNATIVE_TEST
```

- [ ] **Step 2: Create `firmware/lib/ota_updater/ota_updater.h`**

```cpp
// firmware/lib/ota_updater/ota_updater.h
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// One-time init. Call from setup() after WiFi is ready.
// server_base: e.g. "http://logs.research.bike:8000"
// check_interval_ms: milliseconds between polls (e.g. 6*3600*1000 = 21600000)
void ota_updater_init(const char* server_base,
                      const char* device_id,
                      const char* hmac_secret,
                      uint32_t    check_interval_ms);

// Polls server; downloads, verifies, and flashes if newer version available.
// Returns true if update was applied (device reboots before returning false path).
// Safe to call from any task; blocks during download.
bool ota_updater_check_and_apply();

// Exposed for unit testing — pass an arbitrary 65-byte uncompressed P-256 pubkey.
bool ota_version_newer(const char* current, const char* remote);
bool ota_verify_signature_with_key(const uint8_t hash32[32], const uint8_t sig64[64],
                                    const uint8_t pubkey65[65]);

// Production wrapper — uses the compiled-in kOtaPublicKey from ota_pubkey.h.
// Not callable from native tests (requires ota_pubkey.h / device build).
bool ota_verify_signature(const uint8_t hash32[32], const uint8_t sig64[64]);
```

- [ ] **Step 3: Write the failing native version test**

```cpp
// firmware/test/test_ota/test_version.cpp
#include <unity.h>

// Pull in the function under test — include .cpp directly for native builds
// so we don't need a separate compilation unit per test.
#define NATIVE_TEST
#include "../../lib/ota_updater/ota_updater.cpp"

void setUp() {}
void tearDown() {}

void test_remote_newer_patch() {
    TEST_ASSERT_TRUE(ota_version_newer("1.0.0", "1.0.1"));
}
void test_remote_newer_minor() {
    TEST_ASSERT_TRUE(ota_version_newer("1.0.9", "1.1.0"));
}
void test_remote_newer_major() {
    TEST_ASSERT_TRUE(ota_version_newer("0.9.9", "1.0.0"));
}
void test_same_version() {
    TEST_ASSERT_FALSE(ota_version_newer("1.2.3", "1.2.3"));
}
void test_remote_older() {
    TEST_ASSERT_FALSE(ota_version_newer("1.2.3", "1.2.2"));
}
void test_malformed_current() {
    TEST_ASSERT_FALSE(ota_version_newer("bad", "1.0.0"));
}
void test_malformed_remote() {
    TEST_ASSERT_FALSE(ota_version_newer("1.0.0", "bad"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_remote_newer_patch);
    RUN_TEST(test_remote_newer_minor);
    RUN_TEST(test_remote_newer_major);
    RUN_TEST(test_same_version);
    RUN_TEST(test_remote_older);
    RUN_TEST(test_malformed_current);
    RUN_TEST(test_malformed_remote);
    return UNITY_END();
}
```

- [ ] **Step 4: Run native test — expect compile FAIL (no source yet)**

```bash
cd firmware && pio test -e native --filter test_ota/test_version 2>&1 | tail -10
```
Expected: compile error.

- [ ] **Step 5: Implement version comparison in `ota_updater.cpp`**

Create `firmware/lib/ota_updater/ota_updater.cpp` with this skeleton (device-specific code is guarded by `#ifndef NATIVE_TEST`):

```cpp
// firmware/lib/ota_updater/ota_updater.cpp
#include "ota_updater.h"
#include <stdio.h>
#include <string.h>

// ── version comparison ─────────────────────────────────────────────────────

bool ota_version_newer(const char* current, const char* remote) {
    int ca = 0, cb = 0, cc = 0;
    int ra = 0, rb = 0, rc = 0;
    if (sscanf(current, "%d.%d.%d", &ca, &cb, &cc) != 3) return false;
    if (sscanf(remote,  "%d.%d.%d", &ra, &rb, &rc) != 3) return false;
    if (ra != ca) return ra > ca;
    if (rb != cb) return rb > cb;
    return rc > cc;
}

// ── signature verification ─────────────────────────────────────────────────
// (real implementation added in Task 7)
bool ota_verify_signature_with_key(const uint8_t hash32[32], const uint8_t sig64[64],
                                    const uint8_t pubkey65[65]) {
    (void)hash32; (void)sig64; (void)pubkey65;
    return false; // placeholder — filled in Task 7
}

// ── device-only code ───────────────────────────────────────────────────────
#ifndef NATIVE_TEST

#include "ota_pubkey.h"
#include "version.h"

bool ota_verify_signature(const uint8_t hash32[32], const uint8_t sig64[64]) {
    return ota_verify_signature_with_key(hash32, sig64, kOtaPublicKey);
}
#include <Arduino.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>

static const char* s_server_base   = nullptr;
static const char* s_device_id     = nullptr;
static const char* s_hmac_secret   = nullptr;
static uint32_t    s_interval_ms   = 21600000UL; // 6 h default
static uint32_t    s_last_check_ms = 0;

void ota_updater_init(const char* server_base, const char* device_id,
                      const char* hmac_secret, uint32_t check_interval_ms) {
    s_server_base   = server_base;
    s_device_id     = device_id;
    s_hmac_secret   = hmac_secret;
    s_interval_ms   = check_interval_ms;
    s_last_check_ms = 0; // force first check on next call
}

bool ota_updater_check_and_apply() { return false; } // filled in Task 8

#endif // NATIVE_TEST
```

- [ ] **Step 6: Run native version tests — expect PASS**

```bash
cd firmware && pio test -e native --filter test_ota/test_version
```
Expected: 7 tests PASSED.

- [ ] **Step 7: Commit**

```bash
git add firmware/lib/ota_updater/ firmware/test/test_ota/test_version.cpp firmware/platformio.ini
git commit -m "feat(firmware): add OTA updater library skeleton with version comparison"
```

---

## Task 7: Firmware OTA Library — ECDSA P-256 Signature Verification (Native Tests)

**Files:**
- Modify: `firmware/lib/ota_updater/ota_updater.cpp` (implement `ota_verify_signature`)
- Create: `firmware/test/test_ota/test_sig_verify.cpp`

The function takes a pre-computed SHA-256 hash (32 bytes) and raw r‖s signature (64 bytes) and verifies against the embedded public key using mbedtls.

- [ ] **Step 1: Generate native test vectors**

Run this once and capture the output. It prints hardcoded C arrays for the test:

```python
# Run from project root: python -c "$(cat << 'EOF'
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature
import hashlib

key = ec.generate_private_key(ec.SECP256R1())
data = b"door counter test firmware v1"
digest = hashlib.sha256(data).digest()

sig_der = key.sign(data, ec.ECDSA(hashes.SHA256()))
r, s = decode_dss_signature(sig_der)
sig_raw = r.to_bytes(32,'big') + s.to_bytes(32,'big')

pub = key.public_key().public_bytes(
    serialization.Encoding.X962,
    serialization.PublicFormat.UncompressedPoint)

def fmt(b): return ', '.join(f'0x{x:02x}' for x in b)
print(f'// TEST_PUBKEY:\n{{{fmt(pub)}}}\n')
print(f'// TEST_HASH (SHA-256 of test data):\n{{{fmt(digest)}}}\n')
print(f'// TEST_SIG (r||s):\n{{{fmt(sig_raw)}}}')
# EOF
# )"
```

Paste the printed arrays into the test file in the next step.

- [ ] **Step 2: Write the failing native signature verification test**

Replace the placeholder arrays below with the actual values from Step 1:

```cpp
// firmware/test/test_ota/test_sig_verify.cpp
#include <unity.h>
#include <string.h>
#define NATIVE_TEST
#include "../../lib/ota_updater/ota_updater.cpp"

// ── Paste arrays from the Python script output ─────────────────────────────
// 65-byte uncompressed P-256 test point (starts with 0x04)
static const uint8_t TEST_PUBKEY[65] = {
    /* PASTE TEST_PUBKEY bytes here, e.g.: */
    0x04, 0x00, /* ... 63 more bytes ... */
};

static const uint8_t TEST_HASH[32] = {
    /* PASTE TEST_HASH bytes here */
    0x00, /* ... */
};

static const uint8_t TEST_SIG[64] = {
    /* PASTE TEST_SIG bytes here */
    0x00, /* ... */
};
// ──────────────────────────────────────────────────────────────────────────

void setUp() {}
void tearDown() {}

void test_valid_signature_accepted() {
    TEST_ASSERT_TRUE(ota_verify_signature_with_key(TEST_HASH, TEST_SIG, TEST_PUBKEY));
}

void test_corrupted_hash_rejected() {
    uint8_t bad_hash[32];
    memcpy(bad_hash, TEST_HASH, 32);
    bad_hash[0] ^= 0xff;
    TEST_ASSERT_FALSE(ota_verify_signature_with_key(bad_hash, TEST_SIG, TEST_PUBKEY));
}

void test_corrupted_signature_rejected() {
    uint8_t bad_sig[64];
    memcpy(bad_sig, TEST_SIG, 64);
    bad_sig[0] ^= 0xff;
    TEST_ASSERT_FALSE(ota_verify_signature_with_key(TEST_HASH, bad_sig, TEST_PUBKEY));
}

void test_zero_signature_rejected() {
    uint8_t zero_sig[64] = {};
    TEST_ASSERT_FALSE(ota_verify_signature_with_key(TEST_HASH, zero_sig, TEST_PUBKEY));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_valid_signature_accepted);
    RUN_TEST(test_corrupted_hash_rejected);
    RUN_TEST(test_corrupted_signature_rejected);
    RUN_TEST(test_zero_signature_rejected);
    return UNITY_END();
}
```

- [ ] **Step 3: Run native test — expect FAIL (placeholder returns false)**

```bash
cd firmware && pio test -e native --filter test_ota/test_sig_verify 2>&1 | tail -10
```
Expected: `test_valid_signature_accepted` FAILS (returns false).

- [ ] **Step 4: Implement `ota_verify_signature_with_key` in `ota_updater.cpp`**

Add mbedtls includes at the top of `ota_updater.cpp` (outside all `#ifdef` guards, after `#include <string.h>`):

```cpp
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/mpi.h>
```

Replace the placeholder `ota_verify_signature_with_key` with the real implementation:

```cpp
bool ota_verify_signature_with_key(const uint8_t hash32[32], const uint8_t sig64[64],
                                    const uint8_t pubkey65[65]) {
    mbedtls_ecp_group grp;
    mbedtls_ecp_point Q;
    mbedtls_mpi       r, s;

    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_point_init(&Q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    bool ok = false;
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
        mbedtls_ecp_point_read_binary(&grp, &Q, pubkey65, 65) == 0 &&
        mbedtls_mpi_read_binary(&r, sig64,      32) == 0 &&
        mbedtls_mpi_read_binary(&s, sig64 + 32, 32) == 0 &&
        mbedtls_ecdsa_verify(&grp, hash32, 32, &Q, &r, &s) == 0) {
        ok = true;
    }

    mbedtls_ecp_group_free(&grp);
    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    return ok;
}
```

No header or linkage changes needed — `ota_verify_signature_with_key` takes the pubkey as a parameter, so native tests pass `TEST_PUBKEY` directly and no `extern` or `ota_pubkey.h` is required in the native build.

- [ ] **Step 5: Run both native tests — expect all PASS**

```bash
cd firmware && pio test -e native --filter test_ota
```
Expected: 11 tests PASSED (7 version + 4 sig verify).

- [ ] **Step 6: Commit**

```bash
git add firmware/lib/ota_updater/ota_updater.cpp \
        firmware/test/test_ota/test_sig_verify.cpp
git commit -m "feat(firmware): implement ECDSA P-256 signature verification in OTA library"
```

---

## Task 8: Firmware OTA Library — Download and Flash

**Files:**
- Modify: `firmware/lib/ota_updater/ota_updater.cpp` (implement `ota_updater_check_and_apply`)

This is device-only code (`#ifndef NATIVE_TEST`). It uses the existing HMAC signing approach from `firmware/lib/hmac/` for request authentication.

- [ ] **Step 1: Read the hmac lib API**

```bash
cat /home/peter/Projects/DoorCounter/firmware/lib/hmac/hmac.h
```

Note the function signature for generating HMAC request headers — you'll use it in Step 2.

- [ ] **Step 2: Implement `ota_updater_check_and_apply` inside the `#ifndef NATIVE_TEST` block**

Replace the placeholder `bool ota_updater_check_and_apply() { return false; }` with:

```cpp
// Add HMAC headers matching the pattern in firmware/lib/hmac/
// HMAC-SHA256(secret, "{device_id}:{timestamp}:{sha256_hex(body)}")
static void add_hmac_headers(HTTPClient& http) {
    // Empty body hash for GET requests
    static const char* EMPTY_SHA256 =
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    uint32_t ts = (uint32_t)(esp_timer_get_time() / 1000000ULL);
    char msg[256];
    snprintf(msg, sizeof(msg), "%s:%lu:%s", s_device_id, (unsigned long)ts, EMPTY_SHA256);

    // Use hmac lib — adjust call to match actual API in firmware/lib/hmac/hmac.h
    char sig_hex[65];
    hmac_sign(s_hmac_secret, msg, sig_hex); // adjust function name as needed

    http.addHeader("X-Device-Id",       s_device_id);
    http.addHeader("X-Timestamp",       String(ts));
    http.addHeader("X-HMAC-Signature",  sig_hex);
}

static bool download_and_flash(const char* fw_url, size_t expected_size,
                                const uint8_t sig64[64]) {
    const esp_partition_t* target = esp_ota_get_next_update_partition(nullptr);
    if (!target) {
        log_e("[OTA] No update partition found");
        return false;
    }

    esp_ota_handle_t handle;
    if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) {
        log_e("[OTA] esp_ota_begin failed");
        return false;
    }

    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0 /* SHA-256 */);

    HTTPClient http;
    http.begin(fw_url);
    add_hmac_headers(http);
    int code = http.GET();
    if (code != 200) {
        log_e("[OTA] Firmware fetch failed: HTTP %d", code);
        esp_ota_abort(handle);
        mbedtls_sha256_free(&sha_ctx);
        return false;
    }

    WiFiClient* stream = http.getStreamPtr();
    uint8_t buf[4096];
    size_t  written = 0;

    while (written < expected_size) {
        size_t want = min(sizeof(buf), expected_size - written);
        int got = stream->readBytes(buf, want);
        if (got <= 0) break;
        esp_ota_write(handle, buf, got);
        mbedtls_sha256_update(&sha_ctx, buf, got);
        written += got;
    }
    http.end();

    uint8_t hash[32];
    mbedtls_sha256_finish(&sha_ctx, hash);
    mbedtls_sha256_free(&sha_ctx);

    if (written != expected_size) {
        log_e("[OTA] Download truncated (%zu / %zu bytes)", written, expected_size);
        esp_ota_abort(handle);
        return false;
    }

    if (!ota_verify_signature_with_key(hash, sig64, kOtaPublicKey)) {
        log_e("[OTA] SIGNATURE INVALID — aborting, staying on current firmware");
        esp_ota_abort(handle);
        return false;
    }

    if (esp_ota_end(handle) != ESP_OK) {
        log_e("[OTA] esp_ota_end failed");
        return false;
    }
    if (esp_ota_set_boot_partition(target) != ESP_OK) {
        log_e("[OTA] esp_ota_set_boot_partition failed");
        return false;
    }

    log_i("[OTA] Firmware verified and committed — rebooting");
    esp_restart();
    return true; // unreachable
}

bool ota_updater_check_and_apply() {
    if (!s_server_base || !s_device_id || !s_hmac_secret) return false;
    if ((millis() - s_last_check_ms) < s_interval_ms && s_last_check_ms != 0) {
        return false;
    }
    s_last_check_ms = millis();

    char check_url[256];
    snprintf(check_url, sizeof(check_url),
             "%s/ota/check?version=%s", s_server_base, FW_VERSION);

    HTTPClient http;
    http.begin(check_url);
    add_hmac_headers(http);
    int code = http.GET();
    if (code != 200) {
        log_w("[OTA] Check failed: HTTP %d", code);
        http.end();
        return false;
    }

    JsonDocument doc;
    if (deserializeJson(doc, http.getStream()) != DeserializationError::Ok) {
        http.end();
        return false;
    }
    http.end();

    if (!doc["update"].as<bool>()) {
        log_i("[OTA] Firmware up to date (%s)", FW_VERSION);
        return false;
    }

    const char* remote_ver = doc["version"];
    size_t      fw_size    = doc["size"];
    const char* sig_b64    = doc["sig_b64"];

    log_i("[OTA] Update available: %s → %s (%zu bytes)", FW_VERSION, remote_ver, fw_size);

    // Decode base64 signature (64 bytes)
    uint8_t sig64[64];
    size_t  sig_len = 0;
    mbedtls_base64_decode(sig64, sizeof(sig64), &sig_len,
                          (const uint8_t*)sig_b64, strlen(sig_b64));
    if (sig_len != 64) {
        log_e("[OTA] Bad signature length: %zu", sig_len);
        return false;
    }

    char fw_url[256];
    snprintf(fw_url, sizeof(fw_url), "%s/ota/firmware", s_server_base);
    return download_and_flash(fw_url, fw_size, sig64);
}
```

Add `#include <mbedtls/base64.h>` to the includes inside the `#ifndef NATIVE_TEST` block.

- [ ] **Step 3: Verify firmware compiles**

```bash
cd firmware && pio run -e timercam 2>&1 | tail -8
```
Expected: `SUCCESS`.

- [ ] **Step 4: Verify native tests still pass**

```bash
cd firmware && pio test -e native --filter test_ota 2>&1 | tail -5
```
Expected: 11 tests PASSED.

- [ ] **Step 5: Commit**

```bash
git add firmware/lib/ota_updater/ota_updater.cpp
git commit -m "feat(firmware): implement OTA download, ECDSA verify, and flash"
```

---

## Task 9: Wire OTA into Firmware and Run All Tests

**Files:**
- Modify: `firmware/src/main.cpp`

Add a FreeRTOS task that wakes every 6 hours to poll for updates.

- [ ] **Step 1: Add OTA includes and task to `main.cpp`**

Near the top of `firmware/src/main.cpp`, add:

```cpp
#include "ota_updater.h"
```

After the other task definitions in `main.cpp`, add the OTA task:

```cpp
static void ota_task(void*) {
    for (;;) {
        if (WiFi.isConnected()) {
            ota_updater_check_and_apply();
        }
        vTaskDelay(pdMS_TO_TICKS(21600000UL)); // 6 hours
    }
}
```

In `setup()`, after WiFi connects and `g_cfg` is loaded, add:

```cpp
ota_updater_init(
    g_cfg.server_base.c_str(),   // adjust field name to match your config struct
    g_cfg.device_id.c_str(),
    g_cfg.hmac_secret.c_str(),
    21600000UL
);
xTaskCreate(ota_task, "ota", 8192, nullptr, 1, nullptr);
```

> **Note:** The OTA task needs 8 KB stack for mbedtls ECDSA computation and HTTP buffering. If you see stack overflow panics, increase to 12288.

- [ ] **Step 2: Adjust config field names**

Check what fields `g_cfg` actually exposes for the server URL and HMAC secret. Search `main.cpp` or the config struct for existing usage:

```bash
grep -n "g_cfg\." /home/peter/Projects/DoorCounter/firmware/src/main.cpp | head -20
```

Update the `ota_updater_init` call to use the correct field names.

- [ ] **Step 3: Build and verify**

```bash
cd firmware && pio run -e timercam 2>&1 | tail -8
```
Expected: `SUCCESS`.

- [ ] **Step 4: Run all tests**

```bash
cd firmware && pio test -e native
python -m pytest server/ tools/ -v
```
Expected: all PASSED.

- [ ] **Step 5: Commit**

```bash
git add firmware/src/main.cpp
git commit -m "feat(firmware): wire OTA updater into main loop with 6-hour polling task"
```

---

## Deployment Workflow (reference)

To ship a new firmware version:

```bash
# 1. Build
cd firmware && pio run -e timercam

# 2. Sign and stage (from project root)
python tools/deploy_firmware.py \
  firmware/.pio/build/timercam/firmware.bin \
  1.1.0 \
  --key secrets/firmware_signing_key.pem \
  --out-dir server/firmware

# 3. Restart or reload the server — devices will pull on their next 6-hour check.
#    To force immediate update on a specific device, restart its OTA task or reboot.
```

The private key (`secrets/firmware_signing_key.pem`) must exist on the deploy machine. It is never committed and never sent to the server.
