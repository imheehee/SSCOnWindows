"""Stage only the pinned Rust encoder crate and its notices, without Linux tooling."""
from pathlib import Path
import shutil
import subprocess
import tempfile

PIN = "f21ecec771c5b415b959c67e93aa5ed9f91ab7c7"
target = Path(__file__).resolve().parent / "upstream"
if target.exists():
    raise SystemExit(f"Remove the existing staging directory first: {target}")

with tempfile.TemporaryDirectory() as directory:
    subprocess.run(["git", "init", "-q", directory], check=True)
    subprocess.run(["git", "-C", directory, "fetch", "-q", "--depth=1",
                    "https://github.com/AKS-Logic/aptx-adaptive-linux.git", PIN], check=True)
    subprocess.run(["git", "-C", directory, "checkout", "-q", "--detach", PIN], check=True)
    root = Path(directory)
    shutil.copytree(root / "crates/aptx-native", target)
    legacy = target / "r1"
    shutil.copytree(root / "crates/aptx-adaptive", legacy)
    manifest = legacy / "Cargo.toml"
    manifest.write_text(manifest.read_text(encoding="utf-8")
                        .replace("edition.workspace = true", 'edition = "2024"')
                        .replace("license.workspace = true", 'license = "MIT"')
                        .replace("rust-version.workspace = true\n", "")
                        .replace("[lints]\nworkspace = true\n", ""), encoding="utf-8")
    for notice in ("LICENSE", "LEGAL.md"):
        shutil.copy2(root / notice, target)

# Config 3 also needs an active field to encode a complete silent frame.
# Keep the negotiated 25 ms R2 mode fixed even if the host has Linux debug
# overrides in its environment.
encoder = target / "src/encoder.rs"
source = encoder.read_text(encoding="utf-8")
changes = {
    "if !shape.escapes && widths16.iter().all(|&w| w == 0)":
        "if widths16.iter().all(|&w| w == 0)",
    "let cfg = resolve_frame_mode(cfg);":
        "let cfg = apply_frame_mode(cfg, false);",
}
for original, replacement in changes.items():
    if source.count(original) != 1:
        raise SystemExit(f"Unexpected pinned encoder source: {original}")
    source = source.replace(original, replacement)
encoder.write_text(source, encoding="utf-8")
