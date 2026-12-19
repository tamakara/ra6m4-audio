#!/usr/bin/env python3
"""
ra6m4-audio | M3 轻量 ISO-TP + UDS 五服务自动化测试工具 (uds_diag.py)
依赖: pip install python-can

用法示例:
  # 跑全套正/负响应用例 (含多帧 0x22 F195、未解锁 NRC 0x33、错钥 3 次惩罚、正常解锁写 0x2E、S3 超时验证)
  py tools/uds_diag.py --interface slcan --channel COM8 --mode full

  # 拔掉开发板 Type-C 断电重插后，验证 Data Flash 参数与 DTC 掉电不丢
  py tools/uds_diag.py --interface slcan --channel COM8 --mode verify-nvm
"""

import argparse
import struct
import time

import can

TX_ID = 0x700
RX_ID = 0x708
PAD = 0x55


def open_bus(interface: str, channel: str, bitrate: int) -> can.BusABC:
    if interface == "slcan":
        return can.Bus(interface="slcan", channel=channel, bitrate=bitrate)
    if interface == "gs_usb":
        return can.Bus(interface="gs_usb", channel=int(channel), bitrate=bitrate)
    return can.Bus(interface=interface, channel=channel, bitrate=bitrate)


def isotp_send(bus: can.BusABC, pdu: bytes) -> None:
    n = len(pdu)
    if n <= 7:
        frame = bytes([n]) + pdu + bytes([PAD] * (7 - n))
        bus.send(can.Message(arbitration_id=TX_ID, data=frame, is_extended_id=False))
        return

    # 多帧首帧 FF
    ff = bytes([0x10 | ((n >> 8) & 0x0F), n & 0xFF]) + pdu[:6]
    bus.send(can.Message(arbitration_id=TX_ID, data=ff, is_extended_id=False))

    # 等待流控帧 FC
    t0 = time.perf_counter()
    stmin_s = 0.005
    while time.perf_counter() - t0 < 1.0:
        msg = bus.recv(timeout=0.05)
        if msg and msg.arbitration_id == RX_ID and (msg.data[0] & 0xF0) == 0x30:
            stmin_s = (msg.data[2] / 1000.0) if msg.data[2] <= 127 else 0.001
            break
    else:
        raise TimeoutError("等待 ECU 流控帧 FC 超时")

    offset = 6
    sn = 1
    while offset < n:
        chunk = pdu[offset : offset + 7]
        cf = bytes([0x20 | (sn & 0x0F)]) + chunk + bytes([PAD] * (7 - len(chunk)))
        bus.send(can.Message(arbitration_id=TX_ID, data=cf, is_extended_id=False))
        offset += len(chunk)
        sn = (sn + 1) & 0x0F
        time.sleep(stmin_s)


def isotp_recv(bus: can.BusABC, timeout_s: float = 1.0) -> bytes | None:
    t0 = time.perf_counter()
    rx_buf = bytearray()
    expected = 0
    next_sn = 1
    in_multi = False

    while time.perf_counter() - t0 < timeout_s:
        msg = bus.recv(timeout=0.05)
        if not msg or msg.arbitration_id != RX_ID:
            continue
        pci = msg.data[0] & 0xF0
        if pci == 0x00 and not in_multi:
            length = msg.data[0] & 0x0F
            return bytes(msg.data[1 : 1 + length])
        if pci == 0x10 and not in_multi:
            expected = ((msg.data[0] & 0x0F) << 8) | msg.data[1]
            rx_buf.extend(msg.data[2:8])
            in_multi = True
            next_sn = 1
            # 回复 FC (CTS, BS=0, STmin=5ms)
            fc = bytes([0x30, 0x00, 0x05, PAD, PAD, PAD, PAD, PAD])
            bus.send(can.Message(arbitration_id=TX_ID, data=fc, is_extended_id=False))
        elif pci == 0x20 and in_multi:
            sn = msg.data[0] & 0x0F
            if sn != next_sn:
                raise RuntimeError(f"ISO-TP CF 序号错误: 期望 {next_sn}, 实际 {sn}")
            remain = expected - len(rx_buf)
            rx_buf.extend(msg.data[1 : 1 + min(7, remain)])
            next_sn = (next_sn + 1) & 0x0F
            if len(rx_buf) >= expected:
                return bytes(rx_buf)
    return None


def uds_req(bus: can.BusABC, pdu: bytes, expect_resp: bool = True) -> bytes | None:
    isotp_send(bus, pdu)
    if not expect_resp:
        time.sleep(0.08)
        return isotp_recv(bus, timeout_s=0.15)
    return isotp_recv(bus, timeout_s=1.0)


def compute_key(seed_bytes: bytes) -> bytes:
    (seed,) = struct.unpack(">I", seed_bytes)
    key = ((seed ^ 0xA55A5AA5) + 0x13572468) & 0xFFFFFFFF
    return struct.pack(">I", key)


def run_full_suite(bus: can.BusABC) -> None:
    passed = 0
    total = 0

    def check(name: str, req: bytes, ok: bool, resp: bytes | None, note: str = "") -> None:
        nonlocal passed, total
        total += 1
        status = "PASS" if ok else "FAIL"
        if ok:
            passed += 1
        resp_str = resp.hex(" ").upper() if resp is not None else "<NONE>"
        print(f"[{status}] {name:<28} | TX: {req.hex(' ').upper():<20} | RX: {resp_str} {note}")

    # 1. 未知服务 -> NRC 0x11
    req = bytes([0x99, 0x00])
    resp = uds_req(bus, req)
    check("1. 未知服务 NRC 0x11", req, resp == bytes([0x7F, 0x99, 0x11]), resp)

    # 2. 多帧读取 0xF195 固件版本 (ISO-TP FF/FC/CF)
    req = bytes([0x22, 0xF1, 0x95])
    resp = uds_req(bus, req)
    ver_str = resp[3:].decode("ascii", errors="replace") if resp and len(resp) > 3 else ""
    check("2. 多帧读版本 0x22 F195", req, resp is not None and resp[:3] == bytes([0x62, 0xF1, 0x95]) and len(resp) > 10, resp, f'("{ver_str}")')

    # 3. 默认会话写 0x2E -> NRC 0x7F (当前会话不支持)
    req = bytes([0x2E, 0x01, 0x00, 0x02, 0x00])
    resp = uds_req(bus, req)
    check("3. 默认会话写被拒 NRC 0x7F", req, resp == bytes([0x7F, 0x2E, 0x7F]), resp)

    # 4. 切换扩展会话 10 03
    req = bytes([0x10, 0x03])
    resp = uds_req(bus, req)
    check("4. 切扩展会话 10 03", req, resp is not None and resp[:2] == bytes([0x50, 0x03]), resp)

    # 5. 扩展会话未解锁写 0x2E -> NRC 0x33
    req = bytes([0x2E, 0x01, 0x00, 0x02, 0x00])
    resp = uds_req(bus, req)
    check("5. 未解锁写被拒 NRC 0x33", req, resp == bytes([0x7F, 0x2E, 0x33]), resp)

    # 6. 诊断仪保活 3E 00 & 抑制正响应 3E 80
    req = bytes([0x3E, 0x00])
    resp = uds_req(bus, req)
    check("6a. 保活 3E 00 正响应", req, resp == bytes([0x7E, 0x00]), resp)

    req = bytes([0x3E, 0x80])
    resp = uds_req(bus, req, expect_resp=False)
    check("6b. 保活 3E 80 抑制响应", req, resp is None, resp)

    # 7. Seed & Key 正确解锁
    req = bytes([0x27, 0x01])
    resp = uds_req(bus, req)
    seed_ok = resp is not None and len(resp) == 6 and resp[:2] == bytes([0x67, 0x01])
    check("7a. 请求 Seed (27 01)", req, seed_ok, resp)
    if seed_ok:
        key = compute_key(resp[2:6])
        req = bytes([0x27, 0x02]) + key
        resp = uds_req(bus, req)
        check("7b. 发送 Key 解锁 (27 02)", req, resp == bytes([0x67, 0x02]), resp)

    # 8. 解锁后非法参数写 -> NRC 0x31
    req = bytes([0x2E, 0x01, 0x00, 0x09, 0x01])
    resp = uds_req(bus, req)
    check("8. 非法参数写 NRC 0x31", req, resp == bytes([0x7F, 0x2E, 0x31]), resp)

    # 9. 解锁后合法写 0x2E 0100 (EQ=2 BASS, SVC=0 OFF) -> 存 Data Flash
    req = bytes([0x2E, 0x01, 0x00, 0x02, 0x00])
    resp = uds_req(bus, req)
    check("9. 合法写 0x2E 存 DataFlash", req, resp == bytes([0x6E, 0x01, 0x00]), resp)

    # 10. 回读 0x22 0100 校验写入值
    req = bytes([0x22, 0x01, 0x00])
    resp = uds_req(bus, req)
    check("10. 回读 0x22 0100 校验", req, resp == bytes([0x62, 0x01, 0x00, 0x02, 0x00]), resp)

    # 11. 读取历史 DTC (0x22 0102)
    req = bytes([0x22, 0x01, 0x02])
    resp = uds_req(bus, req)
    check("11. 读历史 DTC (0x22 0102)", req, resp is not None and resp[:3] == bytes([0x62, 0x01, 0x02]), resp)

    # 12. 验证 S3 5秒超时回退默认会话且重新上锁
    print("[INFO] 等待 5.5 秒验证 S3 会话超时自动回退与重新上锁...")
    time.sleep(5.5)
    req = bytes([0x2E, 0x01, 0x00, 0x01, 0x01])
    resp = uds_req(bus, req)
    check("12. S3 超时后回默认 NRC 0x7F", req, resp == bytes([0x7F, 0x2E, 0x7F]), resp)

    # 13. 验证 0x27 连续 3 次错钥触发惩罚 (NRC 0x35 -> 0x35 -> 0x36 -> 0x37)
    uds_req(bus, bytes([0x10, 0x03]))
    nrcs = []
    for _ in range(3):
        uds_req(bus, bytes([0x27, 0x01]))
        r = uds_req(bus, bytes([0x27, 0x02, 0x00, 0x00, 0x00, 0x00]))
        nrcs.append(r[2] if r and len(r) == 3 else -1)
    r_lock = uds_req(bus, bytes([0x27, 0x01]))
    nrc_lock = r_lock[2] if r_lock and len(r_lock) == 3 else -1
    check("13. 错钥 3 次惩罚 35/35/36/37", bytes([0x27, 0x02]), nrcs == [0x35, 0x35, 0x36] and nrc_lock == 0x37, r_lock, f"(NRC序列={[hex(x) for x in nrcs]} -> {hex(nrc_lock)})")

    print(f"\n========== UDS 自动化测试汇总: {passed}/{total} PASS ==========")
    print("提示: 请拔掉开发板 Type-C 断电 2 秒后重插，再运行 --mode verify-nvm 验证 Data Flash 掉电保持！")


def run_verify_nvm(bus: can.BusABC) -> None:
    r_cfg = uds_req(bus, bytes([0x22, 0x01, 0x00]))
    r_dtc = uds_req(bus, bytes([0x22, 0x01, 0x02]))
    print(f"[断电重启后回读] 0x22 0100 (EQ/SVC) : {r_cfg.hex(' ').upper() if r_cfg else '<NONE>'}")
    print(f"[断电重启后回读] 0x22 0102 (DTC)    : {r_dtc.hex(' ').upper() if r_dtc else '<NONE>'}")
    if r_cfg == bytes([0x62, 0x01, 0x00, 0x02, 0x00]):
        print("[PASS] Data Flash 掉电保持验证通过！(EQ=2, SVC=0 完好保留)")
    else:
        print("[FAIL] Data Flash 参数未匹配预期 (62 01 00 02 00)")


def run_enable_svc(bus: can.BusABC) -> None:
    uds_req(bus, bytes([0x10, 0x03]))
    r_seed = uds_req(bus, bytes([0x27, 0x01]))
    if r_seed and len(r_seed) == 6 and r_seed[:2] == bytes([0x67, 0x01]):
        if r_seed[2:6] != b"\x00\x00\x00\x00":
            uds_req(bus, bytes([0x27, 0x02]) + compute_key(r_seed[2:6]))
    r_w = uds_req(bus, bytes([0x2E, 0x01, 0x00, 0x01, 0x01]))
    print(f"[UDS 0x2E] 设置 EQ=1(VOCAL), SVC=1(ON) -> {r_w.hex(' ').upper() if r_w else '<NONE>'}")


def main() -> None:
    parser = argparse.ArgumentParser(description="ra6m4-audio M3 UDS/ISO-TP tester")
    parser.add_argument("--interface", default="slcan")
    parser.add_argument("--channel", required=True)
    parser.add_argument("--bitrate", type=int, default=500000)
    parser.add_argument("--mode", choices=["full", "verify-nvm", "enable-svc"], default="full")
    args = parser.parse_args()

    with open_bus(args.interface, args.channel, args.bitrate) as bus:
        if args.mode == "full":
            run_full_suite(bus)
        elif args.mode == "verify-nvm":
            run_verify_nvm(bus)
        else:
            run_enable_svc(bus)


if __name__ == "__main__":
    main()
