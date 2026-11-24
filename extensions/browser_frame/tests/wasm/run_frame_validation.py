#!/usr/bin/env python3
"""Serve and validate the browser frame fixture in headless Chromium."""

from __future__ import annotations

import argparse
import asyncio
import json
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from threading import Thread

from playwright.async_api import async_playwright


async def validate(build_dir: Path) -> None:
    class QuietHandler(SimpleHTTPRequestHandler):
        def log_message(self, format: str, *args: object) -> None:
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), partial(QuietHandler, directory=str(build_dir)))
    thread = Thread(target=server.serve_forever, daemon=True)
    thread.start()
    failures: list[str] = []

    try:
        async with async_playwright() as playwright:
            browser = await playwright.chromium.launch(args=["--no-sandbox", "--disable-dev-shm-usage"])
            try:
                page = await browser.new_page()
                page.on("pageerror", lambda error: failures.append(f"page error: {error}"))
                page.on(
                    "console",
                    lambda message: failures.append(f"console error: {message.text}")
                    if message.type == "error"
                    else None,
                )
                response = await page.goto(
                    f"http://127.0.0.1:{server.server_port}/frame-integration.html", wait_until="load"
                )
                if response is None or not response.ok:
                    raise RuntimeError("frame integration page did not load successfully")
                await page.wait_for_function(
                    "document.body.dataset.status === 'passed' || document.body.dataset.status === 'failed'",
                    timeout=90000,
                )
                status = await page.locator("body").get_attribute("data-status")
                result_text = await page.locator("#result").inner_text()
                outcomes = json.loads(result_text) if status == "passed" else result_text
                if status != "passed":
                    raise RuntimeError(f"WebAssembly frame integration failed:\n{outcomes}")
                if len(outcomes) != 2 or not all(item.get("pass") for item in outcomes):
                    raise RuntimeError(f"Expected two passing route outcomes, got {outcomes!r}")
                if failures:
                    raise RuntimeError("Unexpected browser errors:\n" + "\n".join(failures))
                print(json.dumps({"integration": outcomes}, indent=2))
            finally:
                await browser.close()
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True, help="generated browser frame Wasm fixture directory")
    args = parser.parse_args()
    build_dir = args.build_dir.resolve()
    required = [
        build_dir / "frame-integration.html",
        build_dir / "frame-integration.mjs",
        build_dir / "hg_browser_frame_wasm_integration.mjs",
        build_dir / "hg_browser_frame_wasm_integration.wasm",
        build_dir / "frame-codecs.mjs",
    ]
    missing = [path for path in required if not path.is_file()]
    if missing:
        parser.error("missing browser frame build outputs: " + ", ".join(map(str, missing)))
    asyncio.run(validate(build_dir))


if __name__ == "__main__":
    main()
