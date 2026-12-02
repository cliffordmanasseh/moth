#!/usr/bin/env python3
"""Smoke and protocol test for tools/moth_mcp.py."""
from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SERVER = ROOT / "tools" / "moth_mcp.py"


def _rpc(proc: subprocess.Popen[str], req_id: int, method: str, params: dict | None = None) -> dict:
    payload = {"jsonrpc": "2.0", "id": req_id, "method": method, "params": params or {}}
    assert proc.stdin is not None and proc.stdout is not None
    proc.stdin.write(json.dumps(payload) + "\n")
    proc.stdin.flush()
    line = proc.stdout.readline()
    assert line, "server closed stdout unexpectedly"
    return json.loads(line)


def main() -> int:
    proc = subprocess.Popen(
        [sys.executable, str(SERVER)],
        cwd=str(ROOT),
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        init = _rpc(proc, 1, "initialize", {"protocolVersion": "2024-11-05"})
        assert init["result"]["serverInfo"]["name"] == "moth", init

        assert proc.stdin is not None
        proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
        proc.stdin.flush()

        ping = _rpc(proc, 2, "ping")
        assert ping["result"] == {}, ping

        listed = _rpc(proc, 3, "tools/list")
        names = {t["name"] for t in listed["result"]["tools"]}
        expected = {
            "moth_overview",
            "moth_memory_map",
            "moth_search_params",
            "moth_test",
            "moth_gates",
            "moth_build",
            "moth_sim_check",
            "moth_profile",
            "moth_board_profile",
            "moth_doctor",
            "moth_setup",
            "moth_flash",
            "moth_board_screenshot",
            "moth_sim_run",
        }
        assert names == expected, f"unexpected tool set: {names}"

        overview = _rpc(proc, 4, "tools/call", {"name": "moth_overview", "arguments": {}})
        assert not overview["result"]["isError"]
        assert ".ramfunc" in overview["result"]["content"][0]["text"]

        mem = _rpc(proc, 5, "tools/call", {"name": "moth_memory_map", "arguments": {}})
        assert not mem["result"]["isError"]
        mem_text = mem["result"]["content"][0]["text"]
        assert "SAMPLE" in mem_text and "FLASH" in mem_text, mem_text

        search = _rpc(
            proc,
            6,
            "tools/call",
            {"name": "moth_search_params", "arguments": {"query": "cutoff", "limit": 5}},
        )
        assert not search["result"]["isError"]
        assert "Found " in search["result"]["content"][0]["text"], search

        unknown = _rpc(proc, 7, "tools/call", {"name": "moth_nope", "arguments": {}})
        assert "error" in unknown and unknown["error"]["code"] == -32602, unknown

        bad_mode = _rpc(
            proc,
            8,
            "tools/call",
            {"name": "moth_build", "arguments": {"mode": "invalid"}},
        )
        assert bad_mode["result"]["isError"] is True, bad_mode

        doctor = _rpc(proc, 9, "tools/call", {"name": "moth_doctor", "arguments": {}})
        assert not doctor["result"]["isError"], doctor
        doc_text = doctor["result"]["content"][0]["text"]
        assert "sdk/" in doc_text and "flashenv" in doc_text, doc_text

        bad_flash = _rpc(
            proc,
            10,
            "tools/call",
            {"name": "moth_flash", "arguments": {"image": "does_not_exist.ppf", "mode": "dry_run"}},
        )
        assert bad_flash["result"]["isError"] is True, bad_flash

        bad_setup = _rpc(
            proc,
            11,
            "tools/call",
            {"name": "moth_setup", "arguments": {"action": "invalid"}},
        )
        assert bad_setup["result"]["isError"] is True, bad_setup

        bad_shot = _rpc(
            proc,
            12,
            "tools/call",
            {"name": "moth_board_screenshot", "arguments": {"label": "../bad"}},
        )
        assert bad_shot["result"]["isError"] is True, bad_shot

        bad_sim_empty = _rpc(proc, 13, "tools/call", {"name": "moth_sim_run", "arguments": {}})
        assert bad_sim_empty["result"]["isError"] is True, bad_sim_empty

        bad_sim_escape = _rpc(
            proc,
            14,
            "tools/call",
            {"name": "moth_sim_run", "arguments": {"script": "/etc/passwd"}},
        )
        assert bad_sim_escape["result"]["isError"] is True, bad_sim_escape
    finally:
        if proc.stdin:
            proc.stdin.close()
        rc = proc.wait(timeout=5)
        stderr = proc.stderr.read() if proc.stderr else ""
        assert rc == 0, f"server exited {rc}: {stderr}"

    print("test_moth_mcp: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
