#!/usr/bin/env python3

import argparse
import http.server
import pathlib
import queue
import subprocess
import sys
import threading
import time

from playwright.sync_api import sync_playwright


class FixtureServer(http.server.ThreadingHTTPServer):
    allow_reuse_address = True


def start_native_server(executable, *arguments):
    process = subprocess.Popen(
        [str(executable), *(str(argument) for argument in arguments)],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
    )
    lines = queue.Queue()
    output = []

    def read_output():
        for line in process.stdout:
            text = line.rstrip()
            output.append(text)
            lines.put(text)
        lines.put(None)

    reader = threading.Thread(target=read_output, daemon=True)
    reader.start()
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        try:
            line = lines.get(timeout=max(0.01, deadline - time.monotonic()))
        except queue.Empty:
            break
        if line is None:
            break
        if line.startswith("PORT "):
            return process, int(line.removeprefix("PORT ").strip()), output, reader
    try:
        stop_native_server(process, reader)
    except Exception as error:
        output.append(str(error))
    raise RuntimeError("native server did not report its bound port:\n" + "\n".join(output))


def stop_native_server(process, reader):
    if process.poll() is None:
        process.stdin.write("stop\n")
        process.stdin.flush()
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            reader.join()
            raise RuntimeError("native server did not stop within 15 seconds and was killed")
        reader.join()
        raise RuntimeError("native server did not stop within 10 seconds and was terminated")
    reader.join(timeout=5)
    if reader.is_alive():
        raise RuntimeError("native server output reader did not finish")
    if process.returncode != 0:
        raise RuntimeError(f"native server exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Run the browser remote WebAssembly integration fixture")
    parser.add_argument("--build-dir", type=pathlib.Path, required=True)
    parser.add_argument("--server", type=pathlib.Path, required=True)
    arguments = parser.parse_args()

    build_dir = arguments.build_dir.resolve()
    server_executable = arguments.server.resolve()
    fixture = build_dir / "remote_integration.html"
    if not fixture.is_file():
        parser.error(f"fixture not found: {fixture}")
    if not server_executable.is_file():
        parser.error(f"native server not found: {server_executable}")

    native, websocket_port, native_output, native_reader = start_native_server(server_executable)
    httpd = FixtureServer(
        ("127.0.0.1", 0),
        lambda *args, **kwargs: http.server.SimpleHTTPRequestHandler(
            *args, directory=str(build_dir), **kwargs
        ),
    )
    thread = threading.Thread(target=httpd.serve_forever, daemon=True)
    thread.start()
    http_port = httpd.server_address[1]

    failure = None
    try:
        with sync_playwright() as playwright:
            browser = playwright.chromium.launch(headless=True)
            try:
                page = browser.new_page()
                page_errors = []
                page.on("pageerror", lambda error: page_errors.append(error))
                page.goto(f"http://127.0.0.1:{http_port}/remote_integration.html?port={websocket_port}")
                page.wait_for_function(
                    "() => document.body.dataset.status === 'passed' || "
                    "document.body.dataset.status === 'failed'",
                    timeout=180_000,
                )
                result = page.locator("#result").inner_text()
                print(result)
                if page_errors:
                    raise RuntimeError("browser page errors:\n" + "\n".join(map(str, page_errors)))
                if page.locator("body").get_attribute("data-status") != "passed":
                    raise RuntimeError("browser remote integration failed")
            finally:
                browser.close()
    except Exception as error:
        failure = error
    finally:
        httpd.shutdown()
        httpd.server_close()
        try:
            stop_native_server(native, native_reader)
        except Exception as error:
            if failure is None:
                failure = error
            else:
                failure = RuntimeError(f"{failure}\n{error}")
        if failure is not None:
            print("native server output:\n" + "\n".join(native_output), file=sys.stderr)
            raise failure


if __name__ == "__main__":
    main()
