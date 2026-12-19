#!/usr/bin/env python3
"""Host-side helper for enuma AppSync sideloading:
1. Optional 4 KiB ad-hoc re-signing of a decrypted .ipa (using host ldid-tool or macos-vm).
2. LAN HTTP server serving both direct .ipa download (for Safari -> IPAInstaller) and
   itms-services:// OTA manifest page.
"""
import argparse
import http.server
import os
from pathlib import Path
import plistlib
import shutil
import socket
import socketserver
import subprocess
import sys
import tempfile
import urllib.parse
import zipfile


def get_lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


def extract_ipa_meta(ipa_path: Path):
    with zipfile.ZipFile(ipa_path, "r") as zf:
        for name in zf.namelist():
            parts = name.split("/")
            if len(parts) == 3 and parts[0] == "Payload" and parts[1].endswith(".app") and parts[2] == "Info.plist":
                plist = plistlib.loads(zf.read(name))
                return {
                    "bundle_id": plist.get("CFBundleIdentifier", "org.unixnu.sideloaded"),
                    "version": plist.get("CFBundleShortVersionString", plist.get("CFBundleVersion", "1.0")),
                    "title": plist.get("CFBundleDisplayName", plist.get("CFBundleName", ipa_path.stem)),
                }
    return {"bundle_id": "org.unixnu.sideloaded", "version": "1.0", "title": ipa_path.stem}


def resign_ipa_4k(ipa_path: Path, out_path: Path, ldid_bin: str = "ldid"):
    with tempfile.TemporaryDirectory(prefix="enuma-resign-") as tmp:
        work = Path(tmp)
        with zipfile.ZipFile(ipa_path, "r") as zf:
            zf.extractall(work)
        apps = list((work / "Payload").glob("*.app"))
        if not apps:
            raise RuntimeError("No Payload/*.app found in IPA")
        for app in apps:
            for mp in app.rglob("embedded.mobileprovision"):
                mp.unlink()
            for pp in app.rglob("embedded.provisionprofile"):
                pp.unlink()
            subprocess.run([ldid_bin, "-Hsha256", "-M", "-S", str(app)], check=True)
        with zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED) as zf:
            for p in sorted(work.rglob("*")):
                if p.is_file():
                    zf.write(p, p.relative_to(work).as_posix())
    print(f"Re-signed 4 KiB ad-hoc IPA -> {out_path}")


def serve_ota(ipa_path: Path, port: int, host: str):
    meta = extract_ipa_meta(ipa_path)
    ipa_name = ipa_path.name
    base_url = f"http://{host}:{port}"
    ipa_url = f"{base_url}/{urllib.parse.quote(ipa_name)}"
    manifest_url = f"{base_url}/manifest.plist"

    manifest = plistlib.dumps({
        "items": [{
            "assets": [{"kind": "software-package", "url": ipa_url}],
            "metadata": {
                "bundle-identifier": meta["bundle_id"],
                "bundle-version": meta["version"],
                "kind": "software",
                "title": meta["title"],
            },
        }]
    })

    html = f"""<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>enuma AppSync Sideload</title>
<style>body{{font-family:-apple-system,sans-serif;max-width:560px;margin:40px auto;padding:0 20px;line-height:1.5}}
.btn{{display:block;text-align:center;padding:14px 18px;margin:14px 0;border-radius:12px;text-decoration:none;font-weight:600;color:#fff;background:#007aff}}
.btn.sec{{background:#34c759}}</style></head>
<body><h2>{meta["title"]} ({meta["bundle_id"]} {meta["version"]})</h2>
<p><b>方式 A（推荐，机内直装）：</b>点击下方按钮下载 .ipa 到「文件」，完成后用桌面 <b>IPAInstaller</b> 打开即可自动 4 KiB 重签并安装。</p>
<a class="btn" href="{ipa_url}">1. 下载 {ipa_name} 到「文件」</a>
<p><b>方式 B（itms-services OTA）：</b>若已配置 HTTPS 反向代理，可点此触发 OTA 安装。</p>
<a class="btn sec" href="itms-services://?action=download-manifest&url={urllib.parse.quote(manifest_url, safe='')}">OTA 安装</a>
</body></html>""".encode("utf-8")

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            req_path = urllib.parse.unquote(self.path.split("?", 1)[0])
            if req_path in ("/", "/index.html"):
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(html)))
                self.end_headers()
                self.wfile.write(html)
            elif req_path == "/manifest.plist":
                self.send_response(200)
                self.send_header("Content-Type", "application/xml")
                self.send_header("Content-Length", str(len(manifest)))
                self.end_headers()
                self.wfile.write(manifest)
            elif req_path == "/" + ipa_name:
                st = ipa_path.stat()
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Disposition", f'attachment; filename="{ipa_name}"')
                self.send_header("Content-Length", str(st.st_size))
                self.end_headers()
                with ipa_path.open("rb") as f:
                    shutil.copyfileobj(f, self.wfile, 256 * 1024)
            else:
                self.send_error(404)

    with socketserver.ThreadingTCPServer(("0.0.0.0", port), Handler) as httpd:
        print(f"Serving {ipa_path} at {base_url}/ (Ctrl+C to stop)")
        httpd.serve_forever()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p_resign = sub.add_parser("resign", help="4 KiB ad-hoc re-sign a decrypted .ipa")
    p_resign.add_argument("ipa", type=Path)
    p_resign.add_argument("-o", "--output", type=Path)
    p_resign.add_argument("--ldid", default="ldid")
    p_serve = sub.add_parser("serve", help="Serve .ipa over LAN for Safari -> IPAInstaller / OTA")
    p_serve.add_argument("ipa", type=Path)
    p_serve.add_argument("--port", type=int, default=8088)
    p_serve.add_argument("--host", default=None)
    args = ap.parse_args()
    if args.cmd == "resign":
        out = args.output or args.ipa.with_name(args.ipa.stem + "-4k.ipa")
        resign_ipa_4k(args.ipa.resolve(), out.resolve(), args.ldid)
    elif args.cmd == "serve":
        serve_ota(args.ipa.resolve(), args.port, args.host or get_lan_ip())


if __name__ == "__main__":
    main()
