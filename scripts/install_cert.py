"""Install a DER .cer certificate into offline Windows SOFTWARE hive ROOT & TrustedPublisher stores."""
import hashlib
import struct
import subprocess
import sys

def build_reg_cert_blob(der: bytes) -> bytes:
    # Windows SystemCertificates Blob format: sequence of (prop_id:u32, reserved:u32=1, len:u32, data)
    # Prop 3 = CERT_SHA1_HASH_PROP_ID (20B), Prop 32 = CERT_CERT_PROP_ID (DER bytes)
    sha1 = hashlib.sha1(der).digest()
    blob = bytearray()
    blob += struct.pack("<III", 3, 1, len(sha1)) + sha1
    blob += struct.pack("<III", 32, 1, len(der)) + der
    return bytes(blob)

def main():
    if len(sys.argv) < 3:
        print("Usage: install_cert.py <cert.cer> <hive_root_prefix e.g. HKLM\\OFFSOFT>")
        sys.exit(1)
    der = open(sys.argv[1], "rb").read()
    hive = sys.argv[2]
    thumb = hashlib.sha1(der).hexdigest().upper()
    blob_hex = build_reg_cert_blob(der).hex()
    print(f"Cert SHA1 Thumbprint: {thumb} ({len(der)}B DER, {len(blob_hex)//2}B Blob)")

    for store in ("ROOT", "TrustedPublisher"):
        key = rf"{hive}\Microsoft\SystemCertificates\{store}\Certificates\{thumb}"
        subprocess.check_call(["reg.exe", "add", key, "/v", "Blob", "/t", "REG_BINARY", "/d", blob_hex, "/f"])
    print("Installed certificate into ROOT and TrustedPublisher!")

if __name__ == "__main__":
    main()
