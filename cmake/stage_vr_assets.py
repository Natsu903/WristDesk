#!/usr/bin/env python3
"""Stage and validate WristDesk VR assets for a specific app_key.

Guarantees H12:
- All default_bindings files referenced by actions.json exist.
- All action paths referenced by bindings exist in actions.json.
- Binding app_key matches the configured prod/dev app_key.
"""
import argparse
import json
import pathlib
import shutil
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--src-vr", required=True)
    parser.add_argument("--src-ime", required=True)
    parser.add_argument("--src-asr", required=False, default="")
    parser.add_argument("--src-icons", required=False, default="")
    parser.add_argument("--out-dir", required=True)
    parser.add_argument("--app-key", required=True)
    parser.add_argument("--name-en", required=True)
    parser.add_argument("--name-zh", required=True)
    args = parser.parse_args()

    src_vr = pathlib.Path(args.src_vr)
    src_ime = pathlib.Path(args.src_ime)
    out_dir = pathlib.Path(args.out_dir)

    out_vr = out_dir / "assets" / "vr"
    out_bindings = out_vr / "bindings"
    out_ime = out_dir / "assets" / "ime"
    out_bindings.mkdir(parents=True, exist_ok=True)
    out_ime.mkdir(parents=True, exist_ok=True)

    # 1. Generate wristdesk.vrmanifest
    manifest_in = (src_vr / "wristdesk.vrmanifest.in").read_text(encoding="utf-8")
    manifest_txt = (
        manifest_in.replace("@WRISTDESK_APP_KEY@", args.app_key)
        .replace("@WRISTDESK_DISPLAY_NAME_EN@", args.name_en)
        .replace("@WRISTDESK_DISPLAY_NAME_ZH@", args.name_zh)
    )
    manifest_obj = json.loads(manifest_txt)
    if manifest_obj.get("source") != "builtin":
        print("ERROR: manifest must declare '\"source\": \"builtin\"' for SteamVR auto-launch", file=sys.stderr)
        return 2
    if manifest_obj["applications"][0]["app_key"] != args.app_key:
        print("ERROR: manifest app_key mismatch", file=sys.stderr)
        return 2
    (out_dir / "wristdesk.vrmanifest").write_text(manifest_txt, encoding="utf-8")

    # 2. Copy & validate actions.json
    actions_src = src_vr / "actions.json"
    actions_obj = json.loads(actions_src.read_text(encoding="utf-8"))
    declared_actions = {a["name"]: a["type"] for a in actions_obj.get("actions", [])}
    (out_vr / "actions.json").write_text(
        json.dumps(actions_obj, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )

    # 3. Validate & stage every default binding with matching app_key (fixes Q05/H12!)
    default_bindings = actions_obj.get("default_bindings", [])
    if not default_bindings:
        print("ERROR: actions.json has no default_bindings", file=sys.stderr)
        return 3

    declared_sets = {s["name"] for s in actions_obj.get("action_sets", [])}
    required_sets = {
        "/actions/base",
        "/actions/panel",
        "/actions/scroll",
        "/actions/panel_aux",
    }
    if not required_sets.issubset(declared_sets):
        missing_sets = sorted(required_sets - declared_sets)
        print(f"ERROR: missing required action sets: {', '.join(missing_sets)}", file=sys.stderr)
        return 6
    required_actions = {
        "/actions/base/in/aim": "pose",
        "/actions/base/in/recall": "boolean",
        "/actions/panel/in/select": "boolean",
        "/actions/panel/in/grab": "boolean",
        "/actions/scroll/in/axis": "vector2",
        "/actions/panel/out/tick": "vibration",
    }
    for req_name, req_type in required_actions.items():
        if declared_actions.get(req_name) != req_type:
            print(f"ERROR: missing or mistyped required action {req_name} (expected {req_type})", file=sys.stderr)
            return 6

    for entry in default_bindings:
        expected_ct = entry.get("controller_type", "")
        rel_url = entry["binding_url"]
        binding_src = src_vr / rel_url
        if not binding_src.exists():
            print(f"ERROR: missing binding file: {binding_src}", file=sys.stderr)
            return 4
        bobj = json.loads(binding_src.read_text(encoding="utf-8"))
        b_ct = bobj.get("controller_type", "")
        if expected_ct and b_ct != expected_ct:
            print(f"ERROR: controller_type mismatch in {binding_src}: {b_ct} != {expected_ct}", file=sys.stderr)
            return 7
        bobj["app_key"] = args.app_key

        # Verify every action set & action output exists in actions.json with compatible type
        for set_name, set_data in bobj.get("bindings", {}).items():
            if declared_sets and set_name not in declared_sets:
                print(f"ERROR: unknown action set {set_name} in {binding_src}", file=sys.stderr)
                return 8
            for pose in set_data.get("poses", []):
                out_act = pose.get("output")
                if declared_actions.get(out_act) != "pose":
                    print(f"ERROR: invalid pose action {out_act} in {binding_src}", file=sys.stderr)
                    return 5
            for haptic in set_data.get("haptics", []):
                out_act = haptic.get("output")
                if declared_actions.get(out_act) != "vibration":
                    print(f"ERROR: invalid haptic action {out_act} in {binding_src}", file=sys.stderr)
                    return 5
            for source in set_data.get("sources", []):
                for _in_name, in_obj in source.get("inputs", {}).items():
                    out_act = in_obj.get("output")
                    if out_act not in declared_actions:
                        print(f"ERROR: unknown source action {out_act} in {binding_src}", file=sys.stderr)
                        return 5

        binding_dst = out_vr / rel_url
        binding_dst.parent.mkdir(parents=True, exist_ok=True)
        binding_dst.write_text(
            json.dumps(bobj, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )

    # 4. Copy IME data files
    for item in src_ime.iterdir():
        if item.is_file():
            dst = out_ime / item.name
            if not dst.exists() or dst.stat().st_size != item.stat().st_size or dst.read_bytes() != item.read_bytes():
                shutil.copy2(item, dst)

    # 5. Copy allowed app/tray icons only and prune stale UI PNGs from staged output.
    allowed_icons = {"app_icon.png", "dashboard_thumb.png", "wristdesk.ico", "tray_icon.ico"}
    if args.src_icons:
        src_icons = pathlib.Path(args.src_icons)
        out_icons = out_dir / "assets" / "icons"
        out_icons.mkdir(parents=True, exist_ok=True)
        for existing in list(out_icons.iterdir()):
            if existing.is_file() and existing.suffix.lower() == ".png" and existing.name not in allowed_icons:
                existing.unlink()
        for name in sorted(allowed_icons):
            item = src_icons / name
            if not item.exists():
                print(f"ERROR: missing required icon asset: {item}", file=sys.stderr)
                return 9
            dst = out_icons / name
            if not dst.exists() or dst.stat().st_size != item.stat().st_size or dst.read_bytes() != item.read_bytes():
                shutil.copy2(item, dst)

    # 6. Copy ASR assets (e.g. silero_vad.onnx, optional pre-bundled sense-voice model) recursively when provided
    if args.src_asr:
        src_asr = pathlib.Path(args.src_asr)
        if src_asr.exists():
            out_asr = out_dir / "assets" / "asr"
            out_asr.mkdir(parents=True, exist_ok=True)
            large_file_threshold = 4 * 1024 * 1024
            for item in src_asr.rglob("*"):
                if item.is_file():
                    rel = item.relative_to(src_asr)
                    dst = out_asr / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    should_copy = False
                    if not dst.exists():
                        should_copy = True
                    else:
                        s_stat = item.stat()
                        d_stat = dst.stat()
                        if s_stat.st_size != d_stat.st_size:
                            should_copy = True
                        elif s_stat.st_size > large_file_threshold:
                            should_copy = int(s_stat.st_mtime) != int(d_stat.st_mtime)
                        else:
                            should_copy = item.read_bytes() != dst.read_bytes()
                    if should_copy:
                        shutil.copy2(item, dst)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
