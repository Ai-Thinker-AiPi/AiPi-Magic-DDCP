#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""DDCP 从机模拟器：以 MCP server 身份应答 AiPi-OS（MCP client）的请求。

用途：在真机或本机联调时扮演"插件"，让设备侧的分帧器与解析器有真实对端。

三种用法：
  # 1) 只看数据：把将要回给设备的每一行报文打印出来（核对输入数据用）
  python3 tools/ddcp/sim/plugin_sim.py --dump

  # 2) 本机联调：标准输入输出收发（与 axk_ddcp_stress 或 C 侧探针对接）
  python3 tools/ddcp/sim/plugin_sim.py --stdio < requests.txt

  # 3) 真机：PC 串口接板子的插件总线（UART2，115200 8N1，TX=GPIO13/RX=GPIO14）
  python3 tools/ddcp/sim/plugin_sim.py --port COM8 --baud 115200

协议：一行一条 JSON（`\\n` 分帧），字段见 docs/ddcp-mcp.md。

故障注入（验证设备侧重同步与超时）：
  --fault garbage   每条应答前先发一段二进制垃圾
  --fault dropbyte  每条应答里随机删掉 1 个字节（模拟线上丢字节，验证"整帧丢弃 + 重试"）
  --fault drop      每 N 条应答里丢 N 条（不回应，让设备超时）
  --fault slow      应答延迟，模拟插件慢
"""
from __future__ import annotations

import argparse
import json
import random
import sys
import time

DEFAULT_TOOLS = [
    {"name": "1.1", "description": "radar.person"},
    {"name": "1.2", "description": "radar.distance"},
    {"name": "3.1", "description": "light.on"},
    {"name": "3.2", "description": "light.off"},
]


def _result(req_id: int, value: int) -> str:
    """紧凑档成功响应：只带 result.value。"""
    return json.dumps(
        {"jsonrpc": "2.0", "id": req_id, "result": {"value": value}},
        ensure_ascii=False, separators=(",", ":"),
    )


def _full_result(req_id: int, value: int) -> str:
    """完整 MCP 档响应：content + structuredContent（设备两种都能吃）。"""
    return json.dumps(
        {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "content": [{"type": "text", "text": "ok"}],
                "structuredContent": {"value": value},
                "isError": False,
            },
        },
        ensure_ascii=False,
        separators=(",", ":"),
    )


def _error(req_id: int, code: int, message: str) -> str:
    return json.dumps(
        {"jsonrpc": "2.0", "id": req_id, "error": {"code": code, "message": message}},
        ensure_ascii=False, separators=(",", ":"),
    )


def build_tools(n: int) -> list:
    tools = []
    for k in range(n):
        src = DEFAULT_TOOLS[k % len(DEFAULT_TOOLS)]
        if k < len(DEFAULT_TOOLS):
            tools.append(dict(src))
        else:
            tools.append({"name": f"5.{k}", "description": f"extra.{k}"})
    return tools


def handle(line: str, state: dict, opts) -> list:
    """处理一行请求，返回要回写的报文列表（每条不含换行）。"""
    out = []
    try:
        msg = json.loads(line)
    except Exception:
        return out    # 设备不会发坏 JSON；真坏了就不回

    method = msg.get("method")
    req_id = msg.get("id")
    params = msg.get("params") or {}

    if method == "initialize":
        out.append(json.dumps({
            "jsonrpc": "2.0", "id": req_id,
            "result": {
                "protocolVersion": "2025-06-18",
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "aipi-plugin-sim", "version": "0.1.0"},
            },
        }, ensure_ascii=False, separators=(",", ":")))

    elif method == "notifications/initialized":
        state["ready"] = True

    elif method == "ping":
        out.append(json.dumps({"jsonrpc": "2.0", "id": req_id, "result": {}},
                              ensure_ascii=False, separators=(",", ":")))

    elif method == "tools/list":
        out.append(json.dumps({
            "jsonrpc": "2.0", "id": req_id,
            "result": {"tools": state["tools"]},
        }, ensure_ascii=False, separators=(",", ":")))

    elif method == "tools/call":
        name = params.get("name", "")
        value = (params.get("arguments") or {}).get("value", 0)
        state["calls"] += 1
        try:
            pid, cid = (int(x) for x in name.split("."))
        except Exception:
            out.append(_error(req_id, -32602, "bad tool name"))
            return out
        if pid < 0 or pid > 255 or cid < 0 or cid > 255:
            out.append(_error(req_id, -32602, "tool id out of range"))
            return out
        # 约定：回传入参 +1，便于设备侧核对"值确实来自这个能力"
        out.append(_result(req_id, int(value) + 1))

    else:
        # 设备不会调这些；按 JSON-RPC 回方法不存在
        if req_id is not None:
            out.append(_error(req_id, -32601, "method not found"))

    return out


def wrap(line: str, opts) -> bytes:
    """按故障注入选项包装一行输出。"""
    payload = line.encode() + b"\n"
    if opts.fault == "garbage":
        return bytes(random.randrange(256) for _ in range(random.randrange(1, 24))) + b"\n" + payload
    if opts.fault == "dropbyte" and len(payload) > 8:
        # 模拟"线上丢一个字节"：整帧结构被破坏，设备应整行丢弃并重试，而不是卡死
        cut = random.randrange(4, len(payload) - 2)
        return payload[:cut] + payload[cut + 1:]
    return payload


def dump(opts) -> int:
    """把一轮完整交互将要发送的字节打印出来（核对输入数据）。"""
    state = {"tools": build_tools(opts.tools), "calls": 0, "ready": False}
    seq = [
        {"jsonrpc": "2.0", "id": 1, "method": "initialize",
         "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                    "clientInfo": {"name": "aipi-os", "version": "0.1.0"}}},
        {"jsonrpc": "2.0", "method": "notifications/initialized"},
        {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}},
        {"jsonrpc": "2.0", "id": 3, "method": "tools/call",
         "params": {"name": "3.2", "arguments": {"value": 41}}},
        {"jsonrpc": "2.0", "id": 4, "method": "ping"},
    ]
    print("# 设备 -> 从机（AiPi-OS 发出的请求）与 从机 -> 设备（本模拟器的应答）")
    for req in seq:
        line = json.dumps(req, ensure_ascii=False, separators=(",", ":"))
        print(f"\n[设备] {len(line):3d} B  {line}")
        for resp in handle(line, state, opts):
            print(f"[从机] {len(resp):3d} B  {resp}")
            if len(resp) + 1 > 256:
                print("[WARN] 该行超过 AXK_DDCP_LINE_MAX=256，设备会整行丢弃")
    return 0


def main(argv: list) -> int:
    ap = argparse.ArgumentParser(description="DDCP 从机模拟器（MCP server）")
    ap.add_argument("--stdio", action="store_true", help="标准输入输出收发")
    ap.add_argument("--port", help="串口设备名，如 COM8 或 /dev/ttyUSB0")
    ap.add_argument("--baud", type=int, default=115200, help="波特率（与设备插件总线一致）")
    ap.add_argument("--tools", type=int, default=4, help="tools/list 暴露的工具条数")
    ap.add_argument("--dump", action="store_true", help="只打印一轮交互的报文，不运行")
    ap.add_argument("--fault", choices=["none", "garbage", "dropbyte", "drop", "slow"], default="none")
    ap.add_argument("--drop-every", type=int, default=3, help="--fault drop 时每 N 条丢一条")
    ap.add_argument("--delay-ms", type=int, default=50, help="--fault slow 时的延迟")
    opts = ap.parse_args(argv)

    if opts.dump:
        return dump(opts)

    state = {"tools": build_tools(opts.tools), "calls": 0, "ready": False}
    seen = 0

    if opts.stdio:
        for raw in sys.stdin:
            line = raw.strip()
            if not line:
                continue
            for resp in handle(line, state, opts):
                sys.stdout.buffer.write(wrap(resp, opts))
                sys.stdout.buffer.flush()
        return 0

    if not opts.port:
        ap.error("需要 --stdio / --port / --dump 之一")
        return 2

    try:
        import serial    # pyserial，只有串口模式需要
    except ImportError:
        print("串口模式需要 pyserial：pip install pyserial", file=sys.stderr)
        return 2

    with serial.Serial(opts.port, opts.baud, timeout=0.2) as port:
        buf = b""
        while True:
            chunk = port.read(64)
            if chunk:
                buf += chunk
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    line = line.strip()
                    if not line:
                        continue
                    seen += 1
                    if opts.fault == "drop" and (seen % max(opts.drop_every, 1)) == 0:
                        continue
                    for resp in handle(line.decode("utf-8", "replace"), state, opts):
                        if opts.fault == "slow":
                            time.sleep(opts.delay_ms / 1000.0)
                        port.write(wrap(resp, opts))
            else:
                continue


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
