#!/usr/bin/env python3
"""
ra6m4-audio | M2 CAN/DBC 仿真与自动化测试上位机 (can_sim.py)
依赖: pip install python-can cantools

用法示例 (Windows CANable 2.0 slcan 模式，替换 COMx 为实际端口):
  python tools/can_sim.py --interface slcan --channel COM6 --mode normal --duration 15
  python tools/can_sim.py --interface slcan --channel COM6 --mode timeout
  python tools/can_sim.py --interface gs_usb --channel 0 --mode normal
"""

import argparse
import pathlib
import statistics
import time

import can
import cantools


def open_bus(interface: str, channel: str, bitrate: int) -> can.BusABC:
    if interface == "slcan":
        return can.Bus(interface="slcan", channel=channel, bitrate=bitrate)
    if interface == "gs_usb":
        return can.Bus(interface="gs_usb", channel=int(channel), bitrate=bitrate)
    return can.Bus(interface=interface, channel=channel, bitrate=bitrate)


def run_normal(bus: can.BusABC, db: cantools.database.Database, duration_s: float) -> None:
    msg_bcm = db.get_message_by_name("BCM_VehicleState")
    msg_adas = db.get_message_by_name("ADAS_AlertCmd")

    bcm_cnt = 0
    adas_cnt = 0
    t_start = time.perf_counter()
    next_bcm = t_start
    next_adas = t_start

    status_ts = []
    last_print = t_start

    print(f"[INFO] 开始双向 DBC 通信测试 ({duration_s:.1f}s)...")
    while True:
        now = time.perf_counter()
        elapsed = now - t_start
        if elapsed >= duration_s:
            break

        if now >= next_bcm:
            speed_kmh = round((elapsed * 12.3) % 180.0, 1)
            payload = msg_bcm.encode({
                "VehicleSpeed": speed_kmh,
                "TurnSignal": int(elapsed // 3) % 4,
                "SeatbeltUnbuckled": 1 if int(elapsed) % 4 == 0 else 0,
                "GearPos": 3,
                "AliveCounter": bcm_cnt,
            })
            bus.send(can.Message(arbitration_id=msg_bcm.frame_id, data=payload, is_extended_id=False))
            bcm_cnt = (bcm_cnt + 1) & 0x0F
            next_bcm += 0.100

        if now >= next_adas:
            radar_cm = 30 + int((elapsed * 45) % 220)
            payload = msg_adas.encode({
                "RadarDistance_cm": radar_cm,
                "AdasAlertLevel": 3 if radar_cm < 60 else (2 if radar_cm < 120 else 1),
                "ChimeMuteReq": 0,
                "EqPresetReq": int(elapsed // 5) % 3,
                "AliveCounter": adas_cnt,
            })
            bus.send(can.Message(arbitration_id=msg_adas.frame_id, data=payload, is_extended_id=False))
            adas_cnt = (adas_cnt + 1) & 0x0F
            next_adas += 0.050

        rx = bus.recv(timeout=0.005)
        if rx is not None and rx.arbitration_id == 0x200:
            status_ts.append(time.perf_counter())
            decoded = db.decode_message(rx.arbitration_id, rx.data)
            if now - last_print >= 1.0:
                print(f"  [RX 0x200] {decoded}")
                last_print = now

    if len(status_ts) >= 3:
        deltas_ms = [(b - a) * 1000.0 for a, b in zip(status_ts, status_ts[1:])]
        avg_ms = statistics.mean(deltas_ms)
        max_jitter_us = max(abs(d - 100.0) for d in deltas_ms) * 1000.0
        print("\n========== 0x200 周期实测统计 ==========")
        print(f"收到帧数     : {len(status_ts)}")
        print(f"平均周期     : {avg_ms:.3f} ms")
        print(f"最小/最大周期: {min(deltas_ms):.3f} ms / {max(deltas_ms):.3f} ms")
        print(f"相对100ms抖动: 最大 {max_jitter_us:.1f} us")
    else:
        print("\n[WARN] 未收到足够的 0x200 状态帧，请检查 CANH/CANL 接线、120Ω 终端电阻与 COM 口。")


def run_timeout_test(bus: can.BusABC, db: cantools.database.Database) -> None:
    msg_bcm = db.get_message_by_name("BCM_VehicleState")
    bcm_cnt = 0

    print("[STEP 1] 正常发送 0x100 (2.0s)...")
    t0 = time.perf_counter()
    next_tx = t0
    while time.perf_counter() - t0 < 2.0:
        if time.perf_counter() >= next_tx:
            payload = msg_bcm.encode({
                "VehicleSpeed": 65.5,
                "TurnSignal": 1,
                "SeatbeltUnbuckled": 0,
                "GearPos": 3,
                "AliveCounter": bcm_cnt,
            })
            bus.send(can.Message(arbitration_id=msg_bcm.frame_id, data=payload, is_extended_id=False))
            bcm_cnt = (bcm_cnt + 1) & 0x0F
            next_tx += 0.100
        bus.recv(timeout=0.005)

    print("[STEP 2] 停止发送 0x100，等待 MCU 上报 BcmTimeoutFlag=1 ...")
    t_stop = time.perf_counter()
    detected_ms = None
    while time.perf_counter() - t_stop < 2.0:
        rx = bus.recv(timeout=0.01)
        if rx is not None and rx.arbitration_id == 0x200:
            decoded = db.decode_message(rx.arbitration_id, rx.data)
            if decoded.get("BcmTimeoutFlag") == 1:
                detected_ms = (time.perf_counter() - t_stop) * 1000.0
                print(f"  [PASS] 收到断包超时告警! 实测触发耗时: {detected_ms:.1f} ms | {decoded}")
                break

    if detected_ms is None:
        print("  [FAIL] 2s 内未收到 BcmTimeoutFlag=1")
        return

    print("[STEP 3] 恢复发送 0x100，验证 BcmTimeoutFlag 自动清零...")
    t_rec = time.perf_counter()
    next_tx = t_rec
    recovered = False
    while time.perf_counter() - t_rec < 1.5:
        if time.perf_counter() >= next_tx:
            payload = msg_bcm.encode({
                "VehicleSpeed": 65.5,
                "TurnSignal": 0,
                "SeatbeltUnbuckled": 0,
                "GearPos": 3,
                "AliveCounter": bcm_cnt,
            })
            bus.send(can.Message(arbitration_id=msg_bcm.frame_id, data=payload, is_extended_id=False))
            bcm_cnt = (bcm_cnt + 1) & 0x0F
            next_tx += 0.100
        rx = bus.recv(timeout=0.01)
        if rx is not None and rx.arbitration_id == 0x200:
            decoded = db.decode_message(rx.arbitration_id, rx.data)
            if decoded.get("BcmTimeoutFlag") == 0:
                print(f"  [PASS] 超时告警已自动恢复清零! 耗时: {(time.perf_counter() - t_rec) * 1000.0:.1f} ms")
                recovered = True
                break
    if not recovered:
        print("  [FAIL] 未观察到 BcmTimeoutFlag 恢复为 0")


def main() -> None:
    parser = argparse.ArgumentParser(description="ra6m4-audio M2 CAN/DBC simulator")
    parser.add_argument("--interface", default="slcan", help="python-can interface (slcan / gs_usb)")
    parser.add_argument("--channel", required=True, help="COM port (e.g. COM6) or gs_usb index (0)")
    parser.add_argument("--bitrate", type=int, default=500000, help="CAN bitrate (default 500000)")
    parser.add_argument("--mode", choices=["normal", "timeout"], default="normal")
    parser.add_argument("--duration", type=float, default=15.0, help="Duration in seconds for normal mode")
    args = parser.parse_args()

    dbc_path = pathlib.Path(__file__).resolve().parent.parent / "dbc" / "cockpit_audio.dbc"
    db = cantools.database.load_file(str(dbc_path))
    print(f"[INFO] 已加载 DBC: {dbc_path}")

    with open_bus(args.interface, args.channel, args.bitrate) as bus:
        if args.mode == "normal":
            run_normal(bus, db, args.duration)
        else:
            run_timeout_test(bus, db)


if __name__ == "__main__":
    main()
