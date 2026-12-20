"""Build, verify, and test-sign LG G7 SW49410 ARM64 KMDF SPB-SPI + VHF driver."""
import glob
import os
import shutil
import subprocess
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
WDK_VER = "10.0.26100.6584"
SDK_VER = "10.0.26100.0"

def run(cmd, cwd=None, env=None):
    print("+", " ".join(str(x) for x in cmd))
    p = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True)
    out = (p.stdout + p.stderr).decode("utf-8", errors="replace")
    if out.strip():
        print(out)
    if p.returncode != 0:
        raise SystemExit(p.returncode)
    return out

def fetch_wdk(wdk_root: Path):
    wdk_root.mkdir(parents=True, exist_ok=True)
    for pkg in ("microsoft.windows.wdk.x64", "microsoft.windows.wdk.arm64"):
        dst = wdk_root / pkg
        if (dst / "c").is_dir():
            print(f"Cached: {pkg}")
            continue
        nupkg = wdk_root / f"{pkg}.{WDK_VER}.nupkg"
        url = f"https://api.nuget.org/v3-flatcontainer/{pkg}/{WDK_VER}/{pkg}.{WDK_VER}.nupkg"
        print(f"Downloading {url}...")
        urllib.request.urlretrieve(url, nupkg)
        with zipfile.ZipFile(nupkg, "r") as zf:
            zf.extractall(dst)
        nupkg.unlink()

def find_msvc():
    cands = sorted(glob.glob(r"C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*"))
    for c in reversed(cands):
        p = Path(c)
        if (p / "bin/Hostx64/arm64/cl.exe").is_file():
            return p
    raise SystemExit("MSVC ARM64 cross-compiler not found!")

def find_sdk():
    sdk = Path(r"C:\Program Files (x86)\Windows Kits\10")
    if (sdk / f"Include/{SDK_VER}/shared").is_dir():
        return sdk, SDK_VER
    vers = sorted([p.name for p in (sdk / "Include").iterdir() if p.is_dir() and p.name.startswith("10.0.")])
    if not vers:
        raise SystemExit("Windows SDK not found!")
    return sdk, vers[-1]

def main():
    wdk_root = Path(os.environ.get("WDK_ROOT", str(ROOT / "_wdk")))
    fetch_wdk(wdk_root)

    vc = find_msvc()
    sdk, sdk_ver = find_sdk()
    wdk_arm64 = wdk_root / "microsoft.windows.wdk.arm64/c"
    wdk_x64 = wdk_root / "microsoft.windows.wdk.x64/c"
    # Detect WDK kit version inside package
    wdk_inc_vers = sorted([p.name for p in (wdk_arm64 / "Include").iterdir() if p.is_dir() and p.name.startswith("10.0.")])
    wdk_kit_ver = wdk_inc_vers[-1]
    print(f"MSVC={vc}\nSDK={sdk} ({sdk_ver})\nWDK={wdk_root} ({wdk_kit_ver})")

    out_dir = ROOT / "out"
    pkg_dir = out_dir / "pkg"
    shutil.rmtree(out_dir, ignore_errors=True)
    pkg_dir.mkdir(parents=True)

    env = os.environ.copy()
    env["PATH"] = str(vc / "bin/Hostx64/arm64") + os.pathsep + env["PATH"]
    env["INCLUDE"] = os.pathsep.join([
        str(vc / "include"),
        str(wdk_arm64 / f"Include/{wdk_kit_ver}/km"),
        str(wdk_arm64 / f"Include/{wdk_kit_ver}/shared"),
        str(wdk_arm64 / "Include/wdf/kmdf/1.33"),
        str(sdk / f"Include/{sdk_ver}/shared"),
        str(sdk / f"Include/{sdk_ver}/ucrt"),
    ])
    env["LIB"] = os.pathsep.join([
        str(wdk_arm64 / f"Lib/{wdk_kit_ver}/km/ARM64"),
        str(wdk_arm64 / "Lib/wdf/kmdf/ARM64/1.33"),
    ])

    sys_out = pkg_dir / "sw49410_touch.sys"
    run([
        str(vc / "bin/Hostx64/arm64/cl.exe"),
        "/nologo", "/TC", "/W4", "/WX", "/O2", "/kernel", "/GS", "/Zl",
        "/D_ARM64_", "/DARM64",
        "/DKMDF_VERSION_MAJOR=1", "/DKMDF_VERSION_MINOR=33",
        "/DKMDF_MINIMUM_VERSION_REQUIRED=33",
        "/DNTDDI_VERSION=0x0A00000C", "/D_WIN32_WINNT=0x0A00",
        str(ROOT / "sw49410_touch.c"),
        "/Fe" + str(sys_out),
        "/link", "/driver", "/subsystem:native", "/entry:FxDriverEntry",
        "/nodefaultlib", "/incremental:no", "/integritycheck",
        "bufferoverflowfastfailk.lib",
        "wdfdriverentry.lib", "wdfldr.lib", "vhfkm.lib", "libcntpr.lib",
        "ntoskrnl.lib", "hal.lib",
    ], cwd=out_dir, env=env)

    shutil.copy2(ROOT / "sw49410_touch.inf", pkg_dir / "sw49410_touch.inf")

    infverif = next((wdk_x64 / "Tools").rglob("x64/infverif.exe"))
    run([str(infverif), "/v", str(pkg_dir / "sw49410_touch.inf")], cwd=pkg_dir)

    inf2cat = next((wdk_x64 / "bin").rglob("x86/Inf2Cat.exe"))
    run([str(inf2cat), f"/driver:{pkg_dir}", "/os:10_VB_ARM64"], cwd=pkg_dir)

    # Create test signing certificate using pure .NET in pwsh (zero module/store dependencies)
    pfx = out_dir / "sw49410_test.pfx"
    cer = pkg_dir / "sw49410_test.cer"
    ps_cert = f"""
$ErrorActionPreference = 'Stop'
$rsa = [System.Security.Cryptography.RSA]::Create(2048)
$req = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new('CN=LG G7 SW49410 Test Signer', $rsa, [System.Security.Cryptography.HashAlgorithmName]::SHA256, [System.Security.Cryptography.RSASignaturePadding]::Pkcs1)
$eku = [System.Security.Cryptography.OidCollection]::new()
[void]$eku.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
$req.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($eku, $false))
$cert = $req.CreateSelfSigned([DateTimeOffset]::UtcNow.AddDays(-1), [DateTimeOffset]::UtcNow.AddYears(10))
[IO.File]::WriteAllBytes('{cer}', $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert))
[IO.File]::WriteAllBytes('{pfx}', $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx, 'sw49410'))
Write-Output ("Thumbprint=" + $cert.Thumbprint)
"""
    run(["pwsh", "-NoProfile", "-Command", ps_cert])

    signtool = next((sdk / "bin").rglob("x64/signtool.exe"))
    for target in (pkg_dir / "sw49410_touch.sys", pkg_dir / "sw49410_touch.cat"):
        run([str(signtool), "sign", "/fd", "SHA256", "/f", str(pfx), "/p", "sw49410", str(target)])

    print("SUCCESS! Built and signed package in", pkg_dir)
    for f in sorted(pkg_dir.iterdir()):
        print(f"  {f.name:25s} {f.stat().st_size} bytes")

if __name__ == "__main__":
    main()
