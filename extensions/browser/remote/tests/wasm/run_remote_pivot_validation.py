#!/usr/bin/env python3

from __future__ import annotations

import argparse
import json
import pathlib
import sys
import time

from playwright.sync_api import sync_playwright

from run_remote_validation import start_native_server, stop_native_server

REPO = pathlib.Path(__file__).resolve().parents[5]
DEFAULT_BUILD_DIR = REPO / "build" / "remote-pivot-wasm" / "site"
DEFAULT_SERVER = REPO / "build" / "remote-pivot-native" / "hg_browser_remote_pivot_server"


def validate(port: int) -> None:
    failures = []

    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(args=["--no-sandbox", "--disable-dev-shm-usage"])
        try:
            for route in ("worker", "direct"):
                page = browser.new_page(viewport={"width": 1280, "height": 900})
                page.on("pageerror", lambda error: failures.append(f"page error: {error}"))
                page.on(
                    "console",
                    lambda message: failures.append(f"{route} console error: {message.text}")
                    if message.type == "error" and "unavailable" not in message.text
                    else None,
                )
                page.goto(
                    f"http://127.0.0.1:{port}/?route={route}",
                    wait_until="load",
                )
                page.wait_for_function("document.querySelectorAll('#rows tr').length === 7", timeout=15000)
                seen_revisions = set()
                latest_rows = []
                deadline = time.monotonic() + 15
                while len(seen_revisions) < 5 and time.monotonic() < deadline:
                    latest_rows = page.locator("#rows tr").evaluate_all(
                        "rows => rows.map(row => Object.fromEntries([...row.cells].map(cell => "
                        "[cell.dataset.field, cell.textContent])))"
                    )
                    seen_revisions.add(verify_pivot(latest_rows))
                    page.wait_for_timeout(80)
                if len(seen_revisions) < 5:
                    raise RuntimeError(f"{route} observed only {len(seen_revisions)} distinct revisions")
                if page.locator("#error").is_visible():
                    raise RuntimeError(f"{route} graph error: {page.locator('#error').text_content()}")

                before_reconnect = max(seen_revisions)
                endpoint = f"ws://127.0.0.1:{port}/remote"
                page.locator("#endpoint").fill(endpoint.removesuffix("/remote") + "/unavailable")
                page.locator("#connect").click()
                page.wait_for_function("document.querySelectorAll('#rows tr').length === 0", timeout=5000)
                if page.locator("#error").is_visible():
                    raise RuntimeError(f"{route} graph error after endpoint failure: "
                                       f"{page.locator('#error').text_content()}")
                page.locator("#endpoint").fill(endpoint)
                page.locator("#connect").click()
                page.wait_for_function(
                    "document.querySelectorAll('#rows tr').length === 7 && "
                    "BigInt(document.querySelector('#rows tr[data-depth=\"0\"] "
                    "[data-field=\"max_revision\"]').textContent) > " + str(before_reconnect),
                    timeout=15000,
                )
                latest_rows = page.locator("#rows tr").evaluate_all(
                    "rows => rows.map(row => Object.fromEntries([...row.cells].map(cell => "
                    "[cell.dataset.field, cell.textContent])))"
                )
                if page.locator("#error").is_visible():
                    raise RuntimeError(f"{route} graph error after reconnect: "
                                       f"{page.locator('#error').text_content()}")
                final_revision = verify_pivot(latest_rows)
                print(json.dumps({"route": route, "observed_revisions": sorted(seen_revisions),
                                  "reconnected_revision": final_revision}))
                page.close()
            if failures:
                raise RuntimeError("unexpected browser page errors:\n" + "\n".join(failures))
        finally:
            browser.close()


def verify_pivot(rows: list[dict[str, str]]) -> int:
    if len(rows) != 7:
        raise RuntimeError(f"expected seven flat pivot rows, got {len(rows)}")

    by_key = {(int(row["depth"]), row["warehouse"], row["category"]): row for row in rows}
    grand = by_key.get((0, "—", "—"))
    if grand is None:
        raise RuntimeError("grand total row is missing")
    revision = int(grand["max_revision"])
    if revision == 0:
        raise RuntimeError("late attachment did not sample an already-running source")

    bins = [
        ("East", "Tools", 20, 2),
        ("East", "Parts", 10, 1),
        ("West", "Tools", 30, 3),
        ("West", "Parts", 40, 4),
    ]
    expected: dict[tuple[int, str, str], tuple[int, int, int, int]] = {}
    by_warehouse: dict[str, list[tuple[int, int, int, int]]] = {"East": [], "West": []}
    all_values = []
    for index, (warehouse, category, base_units, base_reserved) in enumerate(bins):
        updates = max(0, (revision + 3 - index) // 4)
        last_revision = 0 if revision < index + 1 else revision - (revision - index - 1) % 4
        values = (base_units + (10 + 5 * index) * updates, base_reserved + updates, 1, last_revision)
        expected[(2, warehouse, category)] = values
        by_warehouse[warehouse].append(values)
        all_values.append(values)

    for warehouse, values in by_warehouse.items():
        expected[(1, warehouse, "—")] = (
            sum(value[0] for value in values),
            sum(value[1] for value in values),
            sum(value[2] for value in values),
            max(value[3] for value in values),
        )
    expected[(0, "—", "—")] = (
        sum(value[0] for value in all_values),
        sum(value[1] for value in all_values),
        sum(value[2] for value in all_values),
        revision,
    )
    for key, values in expected.items():
        row = by_key.get(key)
        if row is None:
            raise RuntimeError(f"pivot row is missing: {key}")
        actual = tuple(int(row[field]) for field in ("units", "reserved", "bins", "max_revision"))
        if actual != values:
            raise RuntimeError(f"pivot row {key} has {actual}, expected {values}")
    if int(grand["reserved"]) != 10 + revision:
        raise RuntimeError("late attachment did not sample the continuing server source")
    return revision


def main() -> None:
    parser = argparse.ArgumentParser(description="Validate the browser remote pivot example")
    parser.add_argument("--build-dir", type=pathlib.Path, default=DEFAULT_BUILD_DIR)
    parser.add_argument("--server", type=pathlib.Path, default=DEFAULT_SERVER)
    arguments = parser.parse_args()

    build_dir = arguments.build_dir.resolve()
    server_executable = arguments.server.resolve()
    required = ("index.html", "main.mjs", "hg_browser_remote_pivot.mjs", "hg_browser_remote_pivot.wasm",
                "frame-codecs.mjs")
    missing = [build_dir / name for name in required if not (build_dir / name).is_file()]
    if missing:
        parser.error("missing Wasm site files: " + ", ".join(map(str, missing)))
    if not server_executable.is_file():
        parser.error(f"native server not found: {server_executable}")

    native = None
    native_output = []
    native_reader = None
    failure = None
    try:
        native, port, native_output, native_reader = start_native_server(
            server_executable, "127.0.0.1", 0, build_dir
        )
        time.sleep(1.25)
        validate(port)
    except Exception as error:
        failure = error
    finally:
        if native is not None and native_reader is not None:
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
