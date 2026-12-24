#!/usr/bin/env python3
"""M24 P5/V5 Montaduo motion project, media catalog, and reference inventory contract acceptance (A10/A16/A28/A45)."""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
APP = ROOT / "src" / "application"

def assert_contains(path: pathlib.Path, needles: list[str], label: str) -> None:
    assert path.exists(), f"missing {label}: {path}"
    text = path.read_text(encoding="utf-8")
    for n in needles:
        assert n in text, f"{label} ({path.name}) missing expected symbol/rule: {n}"

def main() -> int:
    assert_contains(
        APP / "MotionMediaCatalog.cpp",
        ["filterAuthorized", "excluded", "duplicate_content_digest"],
        "MotionMediaCatalog",
    )
    assert_contains(
        APP / "MotionReferences.cpp",
        ["montaduo", "enumerated"],
        "MotionReferences",
    )
    assert_contains(
        APP / "MotionProjectClient.cpp",
        [
            "isAllowedOfflineAction",
            "isAllowedHostAction",
            "motion.project.open",
            "motion.storage.summary",
            "motion.packaging.plan.update",
            "motion.deliveryReceipt",
        ],
        "MotionProjectClient",
    )
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    for src in ["MotionMediaCatalog.cpp", "MotionReferences.cpp", "MotionProjectClient.cpp"]:
        assert src in cmake, f"CMakeLists.txt missing {src}"
    print("test_motion_projects: ok (4/4 contract checks passed)")
    return 0

if __name__ == "__main__":
    sys.exit(main())
