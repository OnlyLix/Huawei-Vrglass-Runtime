#!/usr/bin/env python3
"""Read hwrx.config.json and turn it into environment variables.

Both the runtime (monado-service / huawei driver) and our test client are
configured through environment variables. This tool owns the mapping, so no
script has to hard-code a value any more.

Usage:
  python hwrx_config.py                 # PowerShell: $env:NAME='value'
  python hwrx_config.py --format cmd    # cmd.exe: set NAME=value
  python hwrx_config.py --dump          # key / value / where the value came from
  python hwrx_config.py --force         # let the config file win over the shell

Rules that keep old scripts working:
  * a variable already set in the shell wins, unless --force
  * kinds:
      num   - always emit the number
      str   - always emit the text
      bool  - emit 1 or 0 (the consumer parses the value, atoi style)
      flag  - emit 1 only when true; stay silent when false, because the
              consumer treats mere presence as "on"
      flag_inv - the inverse: emit 1 only when the setting is false
  * null in the config means "do not touch this variable"
"""

import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CONFIG = os.path.join(os.path.dirname(HERE), "hwrx.config.json")

# (section, key, env name, kind)
MAPPING = [
    # ---- compositor / runtime ----
    ("compositor", "gpu_index", "XRT_COMPOSITOR_FORCE_GPU_INDEX", "num"),
    ("compositor", "client_gpu_index", "XRT_COMPOSITOR_FORCE_CLIENT_GPU_INDEX", "num"),
    ("compositor", "desired_mode", "XRT_COMPOSITOR_DESIRED_MODE", "num"),
    ("compositor", "present_mode", "XRT_COMPOSITOR_PRESENT_MODE", "str"),
    ("compositor", "refresh_hz", "HWRX_REFRESH_HZ", "str"),
    # 用户手动选择的显示输出（HWRX_OUTPUT|1|适配器|显示器|设备名）。默认空：
    # 未选择时不输出该变量，运行时拒绝启动，不再自动识别或改用其他显示器。
    ("compositor", "display_output", "XRT_COMPOSITOR_MONITOR", "str"),
    # 仅开发者选项「非华为设备也正常输出」：设为 true 时非华为显示器也按正常 VR 输出方式输出。
    ("compositor", "allow_non_huawei_output", "HWRX_ALLOW_NON_HUAWEI_OUTPUT", "bool"),
    # 仅开发者选项「兼容模式」：设为 true 时 OpenXR 客户端仅对投影层裁剪越界矩形。
    ("compositor", "compat_mode", "HWRX_COMPAT_MODE", "bool"),
    ("compositor", "exclusive", "XRT_COMPOSITOR_EXCLUSIVE", "flag"),
    ("compositor", "preferred_image_count", "XRT_COMPOSITOR_PREFERRED_IMAGE_COUNT", "num"),
    ("compositor", "use_display_timing", "XRT_COMPOSITOR_USE_DISPLAY_TIMING", "bool"),
    ("compositor", "scale_percent", "XRT_COMPOSITOR_SCALE_PERCENTAGE", "num"),
    ("compositor", "mesh_size", "XRT_MESH_SIZE", "num"),
    # "bool", not "flag": false must reach Monado as 0. As a flag the key was
    # dropped, Monado fell back to its compute default and the per-eye vertex
    # rotation (the only place the glasses' 90 deg panel rotation is applied)
    # never ran.
    ("compositor", "compute", "XRT_COMPOSITOR_COMPUTE", "bool"),
    ("compositor", "null_compositor", "XRT_COMPOSITOR_NULL", "flag"),
    ("compositor", "log", "XRT_COMPOSITOR_LOG", "str"),
    # Output window (glasses picture) taskbar entry. Default off: the window is
    # created as a tool window so only the control centre sits in the taskbar.
    ("compositor", "window_taskbar", "HWRX_WINDOW_TASKBAR", "bool"),
    # Desktop preview window: "both" mirrors the exact frame sent to the
    # glasses panel (both eyes, lens pre-distortion), "left"/"right" mirrors a
    # single eye. null leaves the variable unset, which means no preview window.
    ("compositor", "window_peek", "XRT_WINDOW_PEEK", "str"),
    # ---- runtime lifetime ----
    # "bool": 0 must reach the service as a real value, otherwise the idle
    # session silently stays on and the display is never released.
    ("runtime", "idle_session", "HWRX_IDLE_SESSION", "bool"),
    # ---- runtime overlay menu guard ----
    ("menu", "require_input_device", "HWRX_MENU_REQUIRE_INPUT", "bool"),
    # ---- in-compositor desktop preview window + game window shrink ----
    ("preview", "enabled", "HWRX_PREVIEW_ENABLE", "bool"),
    ("preview", "aspect", "HWRX_PREVIEW_ASPECT", "str"),
    ("preview", "width", "HWRX_PREVIEW_W", "num"),
    ("preview", "height", "HWRX_PREVIEW_H", "num"),
    ("preview", "fps", "HWRX_PREVIEW_FPS", "num"),
    ("window", "shrink_game", "HWRX_SHRINK_GAME", "bool"),
    ("driver", "seated_app_mode", "HWRX_SEATED_APP_MODE", "str"),
    # ---- rendering policy / picture ----
    ("render", "viewport_scale_percent", "OXR_VIEWPORT_SCALE_PERCENTAGE", "num"),
    ("render", "ipd_mm", "OXR_DEBUG_IPD_MM", "num"),
    ("render", "origin_offset_x", "XRT_TRACKING_ORIGIN_OFFSET_X", "num"),
    ("render", "origin_offset_y", "XRT_TRACKING_ORIGIN_OFFSET_Y", "num"),
    ("render", "origin_offset_z", "XRT_TRACKING_ORIGIN_OFFSET_Z", "num"),
    ("render", "distortion_off", "HUAWEI_DIST_OFF", "bool"),
    ("render", "dist_gain", "HUAWEI_DIST_GAIN", "num"),
    ("render", "dist_edge", "HUAWEI_DIST_EDGE", "num"),
    ("render", "ca_left", "HUAWEI_CA_L", "bool"),
    ("render", "ca_right", "HUAWEI_CA_R", "bool"),
    ("render", "ca_sign", "HUAWEI_CA_SIGN", "num"),
    ("render", "fov_left", "HUAWEI_FOV_L", "str"),
    ("render", "fov_right", "HUAWEI_FOV_R", "str"),
    # 1225改进3 r3 (D1/D2): developer-only pose timing switches, default off.
    ("render", "pose_honest_ts", "HWRX_HONEST_TS", "flag"),
    ("render", "pose_lead_relax", "HWRX_RELAX_MAX_LEAD", "flag"),
    # ---- driver ----
    ("driver", "disable", "HUAWEI_DISABLE", "bool"),
    ("driver", "log", "HUAWEI_LOG", "str"),
    ("driver", "vendor_frame", "HUAWEI_VENDOR_FRAME", "bool"),
    ("driver", "origin_from_vendor", "HUAWEI_ORIGIN_FROM_VENDOR", "bool"),
    ("driver", "pose_axis", "HUAWEI_POSE_AXIS", "str"),
    ("driver", "pose_offset", "HUAWEI_POSE_OFFSET", "str"),
    # ---- input ----
    ("input", "stick_deadzone_center", "HUAWEI_STICK_DZ", "num"),
    ("input", "stick_deadzone_outer", "HUAWEI_STICK_DZ_OUT", "num"),
    ("input", "trigger_threshold", "HUAWEI_TRIG_THRESHOLD", "num"),
    ("input", "aim_q", "HWRX_AIM_Q", "str"),
    # ---- CF20 fixed-position 3DoF handheld (tools/fusion/hwrx-fusion.exe) ----
    ("cf20", "enabled", "HWRX_CF20_ENABLE", "bool"),
    ("cf20", "profile", "HWRX_CF20_PROFILE", "num"),
    ("cf20", "offset_right_m", "HWRX_CF20_OFFSET_RIGHT", "num"),
    ("cf20", "offset_up_m", "HWRX_CF20_OFFSET_UP", "num"),
    ("cf20", "offset_forward_m", "HWRX_CF20_OFFSET_FORWARD", "num"),
    ("cf20", "deadzone", "HWRX_CF20_DEADZONE", "num"),
    # ---- play area (chaperone / STAGE bounds) ----
    ("play_area", "width", "HUAWEI_PLAY_W", "num"),
    ("play_area", "depth", "HUAWEI_PLAY_H", "num"),
    ("play_area", "radius", "HUAWEI_PLAY_RADIUS", "num"),
    ("play_area", "warn", "HUAWEI_PLAY_WARN", "num"),
    ("play_area", "center_x", "HUAWEI_PLAY_CX", "num"),
    ("play_area", "center_z", "HUAWEI_PLAY_CZ", "num"),
    ("play_area", "floor", "HUAWEI_PLAY_FLOOR", "num"),
    ("play_area", "eye", "HUAWEI_PLAY_EYE", "num"),
    # ---- desktop mode ----
    # Debug-only texture size override; normal desktop size follows the monitor.
    ("desktop", "texture_w", "HUAWEI_DESKTOP_TEX_W", "num"),
    ("desktop", "texture_h", "HUAWEI_DESKTOP_TEX_H", "num"),
    # ---- passthrough ----
    ("passthrough", "camera", "HWRX_PT_CAM", "num"),
    # ---- debug ----
    ("debug", "debug_gui", "XRT_DEBUG_GUI", "flag"),
    ("debug", "print_options", "XRT_PRINT_OPTIONS", "flag"),
    ("debug", "debug_entrypoints", "OXR_DEBUG_ENTRYPOINTS", "flag"),
    ("debug", "csv", "HWRX_CSV", "str"),
]


def load_config(path=CONFIG):
    # utf-8-sig: tolerate a UTF-8 BOM (Windows editors add one); json.load with
    # plain utf-8 fails on it and the whole config mapping is silently skipped.
    with open(path, "r", encoding="utf-8-sig") as f:
        return json.load(f)


def fmt(value, kind):
    if kind in ("flag", "flag_inv"):
        return "1"
    if kind == "bool":
        return "1" if value else "0"
    text = ("%.6f" % float(value)).rstrip("0").rstrip(".")
    return text if text else "0"


def enabled(value, kind):
    """Should this row be emitted at all?"""
    if value is None:
        return False
    if kind == "str" and str(value).strip() == "":
        # 空字符串等同于“未设置”，尤其是 compositor.display_output 默认空：
        # 不能把 XRT_COMPOSITOR_MONITOR 设成空串后让旧逻辑误以为有选择。
        return False
    if kind == "flag":
        return bool(value)
    if kind == "flag_inv":
        return not bool(value)
    return True


def collect(cfg, force=False):
    """Return [(env, value, source)] for every mapped key."""
    out = []
    for section, key, env, kind in MAPPING:
        value = cfg.get(section, {}).get(key)
        if not enabled(value, kind):
            if env in os.environ:  # the shell set it, report it as such
                out.append((env, os.environ[env], "shell"))
            continue
        text = fmt(value, kind) if kind not in ("num", "str") else (
            str(value) if kind == "str" else fmt(value, kind))
        if not force and env in os.environ:
            out.append((env, os.environ[env], "shell"))
            continue
        out.append((env, text, "config"))

    # ---- derived: 直连 / 扩展 / 独占全屏（实验） ---------------------------
    # One user facing choice, two environment variables: direct is borderless
    # fullscreen on the glasses panel's monitor, extended is a normal window on
    # that monitor so the Windows desktop stays visible. exclusive is the
    # developer-only experimental mode that additionally asks the Vulkan
    # compositor to acquire application-controlled true exclusive fullscreen.
    mode = str(cfg.get("compositor", {}).get("output_mode") or "").strip().lower()
    if mode in ("direct", "extended", "exclusive"):
        direct = mode in ("direct", "exclusive")
        for env, text in (("XRT_COMPOSITOR_EXCLUSIVE", "1" if direct else "0"),
                          ("XRT_COMPOSITOR_WINDOWED", "0" if direct else "1")):
            if not force and env in os.environ and os.environ[env].strip() != "":
                out.append((env, os.environ[env], "shell"))
            else:
                out.append((env, text, "config"))
        if mode == "exclusive":
            # 独占全屏（实验）是固定组合：应用控制型真独占 + 运行时抑制预览窗 +
            # 会话期间强制保持输出窗口在前台。仅开发者模式可选。
            for env, text in (("HWRX_FSE_APP_CONTROLLED", "1"),
                              ("HWRX_KEEP_FOREGROUND", "session")):
                if not force and env in os.environ and os.environ[env].strip() != "":
                    out.append((env, os.environ[env], "shell"))
                else:
                    out.append((env, text, "config"))
    return out


def main():
    ap = argparse.ArgumentParser(description="hwrx tunables to environment variables")
    ap.add_argument("--format", choices=["ps1", "cmd"], default="ps1")
    ap.add_argument("--dump", action="store_true")
    ap.add_argument("--force", action="store_true", help="config wins over the shell")
    ap.add_argument("--config", default=CONFIG)
    args = ap.parse_args()

    try:
        cfg = load_config(args.config)
    except Exception as exc:  # noqa: BLE001 - report and fail loudly
        sys.stderr.write("config error: %s\n" % exc)
        return 2

    rows = collect(cfg, args.force)

    if args.dump:
        print("%-38s %-12s %s" % ("VARIABLE", "VALUE", "SOURCE"))
        for env, value, source in rows:
            print("%-38s %-12s %s" % (env, value, source))
        return 0

    for env, value, _source in rows:
        if args.format == "cmd":
            print("set %s=%s" % (env, value))
        else:
            print("$env:%s='%s'" % (env, value))
    return 0


if __name__ == "__main__":
    sys.exit(main())

