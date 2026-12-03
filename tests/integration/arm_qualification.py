"""Build three board assemblies, validate virgin images and execute two MPS2 handoffs."""
import argparse
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/config"))
sys.path.insert(0, str(ROOT / "tools/image"))
import board_config as board
import uff_image


def run(command, *, capture=False, **kwargs):
    return subprocess.run(list(map(str, command)), check=True, text=True,
                          stdout=subprocess.PIPE if capture else None, **kwargs)


def sign(raw, profile, key, key_id, name):
    return uff_image.pack_image(key, raw, vendor=profile["vendor_id"],
                                product=profile["product_id"], component=profile["component_id"],
                                key_id=key_id, version=profile["boot_version"], counter=1,
                                link_address=profile["addresses"][name],
                                envelope_size=profile["envelope_size"], kind=1 if name == "primary" else 2)


def qualify_cpu(out, cpu, board_build, key, public):
    out.mkdir()
    machine = {"cortex-m3": "mps2-an385", "cortex-m4": "mps2-an386"}[cpu]
    config = {"sram_base": 0x20000000, "sram_size": 16384}
    base = ROOT / "tests/integration/arm"
    arch = ROOT / "ports/arch/cortex_m"
    startup = ROOT / "examples/firmware/startup.S"
    generated = board_build / "generated"
    platform = ROOT / "ports/vendor/stm32"
    library = board_build / "platform/libuff.a"
    gcc = ["arm-none-eabi-gcc", "-mcpu=" + cpu, "-mthumb", "-mfloat-abi=soft", "-Os",
           "-ffreestanding", "-ffunction-sections", "-fdata-sections", "-DUFF_EXTERNAL_IRQS=64",
           "-nostartfiles", "--specs=nano.specs", "--specs=nosys.specs", "-Wl,--gc-sections",
           "-I" + str(ROOT / "include"), "-I" + str(arch), "-I" + str(out),
           "-I" + str(generated), "-I" + str(platform)]
    boot_ld, app_ld = out / "boot.ld", out / "app.ld"
    boot_ld.write_text(board.linker(0, 65536, config))
    app_ld.write_text(board.linker(0x10200, 16000, config))
    firmware = ROOT / "examples/firmware"
    run(gcc + ["-I" + str(firmware), "-T", app_ld, base / "probe_entry.S", base / "probe_app.c",
               firmware / "reference_self_test.c", platform / "stm32_system.c", "-o", out / "app.elf"])
    run(["arm-none-eabi-objcopy", "-O", "binary", out / "app.elf", out / "app.bin"])
    image = uff_image.pack_image(key, (out / "app.bin").read_bytes(),
                                 vendor=1, product=2, component=3, key_id=7,
                                 version="1.3.0", counter=1, link_address=0x10200)
    blob = out / "app.ufi"
    blob.write_bytes(image)
    public_bytes = ", ".join(map(str, public.read_bytes()))
    (out / "probe_config.h").write_text(
        f"#define UFF_TEST_IMAGE_SIZE {len(image)}u\n#define UFF_TEST_PUBLIC {{{public_bytes}}}\n")
    run(gcc + ["-T", boot_ld, startup, base / "probe_boot.c", arch / "cortex_m.c",
               arch / "transfer.S", platform / "stm32_image.c", library, "-o", out / "boot.elf"])
    command = ["qemu-system-arm", "-M", machine, "-nographic", "-monitor", "none",
               "-semihosting-config", "enable=on,target=native", "-kernel", out / "boot.elf",
               "-device", f"loader,file={blob},addr=0x10000,force-raw=on"]
    result = run(command, capture=True, stderr=subprocess.STDOUT, timeout=20)
    if not all(mark in result.stdout for mark in ("UFF_QEMU_SIGNED_HANDOFF_PASS",
                                                  "UFF_QEMU_APP_TIMEBASE_PASS")):
        raise RuntimeError("missing signed application handoff output: " + result.stdout)
    (out / "qemu.log").write_text(result.stdout)
    print(machine, result.stdout.strip(), flush=True)


def qualify_write_policy(directory, cpu, root_domain):
    test = ROOT / "tests/integration/arm"
    gen = directory / "generated"
    soc = ROOT / "ports/vendor/stm32"
    name = "root-domain" if root_domain else "app-domain"
    artifact = directory / name
    artifact.mkdir()
    ld = artifact / "probe.ld"
    ld.write_text(board.linker(0, 65536, {"sram_base": 0x20000000, "sram_size": 65536}))
    opts = ["-DUFF_STAGE0_BUILD=1"] if root_domain else []
    run(["arm-none-eabi-gcc", "-mcpu=" + cpu, "-mthumb", "-mfloat-abi=soft", "-Os",
         "-ffunction-sections", "-fdata-sections", "-DUFF_EXTERNAL_IRQS=64", *opts,
         "-nostartfiles", "--specs=nano.specs", "--specs=nosys.specs", "-Wl,--gc-sections",
         "-I" + str(ROOT / "include"), "-I" + str(soc), "-I" + str(gen),
         "-T", ld, ROOT / "examples/firmware/startup.S", gen / "board_config.c",
         soc / "write_policy.c", test / "probe_policy.c", "-o", artifact / "probe.elf"])
    cmd = ["qemu-system-arm", "-M", "mps2-an385" if cpu == "cortex-m3" else "mps2-an386",
           "-nographic", "-monitor", "none", "-semihosting-config", "enable=on,target=native",
           "-kernel", artifact / "probe.elf"]
    result = run(cmd, capture=True, stderr=subprocess.STDOUT, timeout=15)
    if "UFF_QEMU_FLASH_DOMAIN_PASS" not in result.stdout:
        raise RuntimeError(result.stdout)
    (artifact / "qemu.log").write_text(result.stdout)


def qualify(out):
    # Keep private test keys outside any published build/CI output, and remove
    # them even when tool execution fails.
    report = {
        "version": (ROOT / "VERSION").read_text().strip(), "boards": {}, "qemu": [],
        "physical_hil": "not_executed", "inputs": {},
        "toolchain": {tool: run([tool, "--version"], capture=True).stdout.splitlines()[0]
                      for tool in ("cmake", "arm-none-eabi-gcc", "qemu-system-arm")},
    }
    with tempfile.TemporaryDirectory() as temp:
        temporary = Path(temp)
        key, public = temporary / "app.pem", temporary / "app.sec1"
        root_key, root_pub = temporary / "root.pem", temporary / "root.sec1"
        uff_image.keygen(key, public)
        uff_image.keygen(root_key, root_pub)
        report["test_key_sha256"] = {purpose: hashlib.sha256(path.read_bytes()).hexdigest()
                                     for purpose, path in (("app", public), ("stage0", root_pub))}
        for source in sorted((ROOT / "boards").glob("*/*.toml")):
            name = source.parent.name + "-" + source.stem
            directory = out / name
            two_stage = source.stem == "two-stage"
            options = ([f"-DUFF_ROOT_PUBLIC_KEY={root_pub}", "-DUFF_ROOT_KEY_ID=9"]
                       if two_stage else [])
            run(["cmake", "-S", ROOT / "examples/firmware", "-B", directory, "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=MinSizeRel", f"-DUFF_BOARD={source}",
                 f"-DUFF_PUBLIC_KEY={public}", "-DUFF_KEY_ID=7", *options])
            run(["cmake", "--build", directory, "--parallel", "3"])
            profile = json.loads((directory / "generated/host.json").read_text())
            boot = (directory / "boot.bin").read_bytes()
            boot_digest = hashlib.sha256(boot).hexdigest()
            cmd = [sys.executable, ROOT / "tools/config/factory.py", "--board", source,
                   "--public-key", public, "--key-id", "7", "--boot-sha256", boot_digest,
                   "--out", directory / "factory"]
            qualify_write_policy(directory, profile["cpu"], False)
            if two_stage:
                qualify_write_policy(directory, profile["cpu"], True)
                cmd += ["--root-public-key", root_pub, "--root-key-id", "9"]
            inputs = ["--boot", directory / "boot.bin"]
            for role in ("primary", "stage1a", "stage1b"):
                if role not in profile["addresses"]:
                    continue
                module = "app" if role == "primary" else role
                path = directory / (module + ".ufi")
                data = (directory / (module + ".bin")).read_bytes()
                path.write_bytes(sign(data, profile, key if role == "primary" else root_key,
                                      7 if role == "primary" else 9, role))
                inputs += ["--" + role, path]
            if two_stage:
                stage_cmd = [sys.executable, ROOT / "tools/config/factory.py", "--board", source,
                             "--public-key", public, "--key-id", "7", "--root-public-key", root_pub,
                             "--root-key-id", "9", "--out", directory / "maintenance"]
                run(stage_cmd + ["stage1", "--stage1", directory / "stage1b.ufi"])
                run(stage_cmd + ["verify-stage1"])
            run(cmd + ["build"] + inputs)
            run(cmd + ["verify"])
            image_path = directory / "factory/factory.bin"
            pristine = image_path.read_bytes()
            offset = profile["partitions"]["state0"][0]
            corrupted = bytearray(pristine)
            corrupted[offset] = 0
            image_path.write_bytes(corrupted)
            try:
                check = subprocess.run(list(map(str, cmd + ["verify"])), capture_output=True, text=True)
                if check.returncode == 0 or "verified reconstruction" not in check.stderr:
                    raise RuntimeError("factory integrity did not detect an altered journal")
            finally:
                image_path.write_bytes(pristine)
            run(cmd + ["verify"])
            board_facts = {}
            for elf in sorted(directory.glob("*.elf")):
                payload = elf.with_suffix(".bin").read_bytes()
                undefined = run(["arm-none-eabi-nm", "-u", elf], capture=True).stdout.strip()
                if undefined:
                    raise RuntimeError(f"unresolved ARM symbols in {elf}: {undefined}")
                symbols = run(["arm-none-eabi-nm", "--defined-only", elf], capture=True).stdout.splitlines()
                pulse = next((int(line.split()[0], 16) for line in symbols
                              if line.split()[-1].split(".")[0] == "pulse"), None)
                ram = profile["sram_base"]
                if pulse is None or not ram <= pulse < ram + profile["sram_size"]:
                    raise RuntimeError(f"{elf}: Flash pulse was not linked into SRAM")
                board_facts[elf.name] = {"flash_pulse_vma": hex(pulse),
                    "bin_bytes": len(payload), "sha256": hashlib.sha256(payload).hexdigest(),
                    "size": run(["arm-none-eabi-size", elf], capture=True).stdout.splitlines()[-1].strip(),
                }
            report["boards"][name] = board_facts
            report["inputs"][name] = {
                "board": source.relative_to(ROOT).as_posix(),
                "board_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
                "profile_sha256": hashlib.sha256((directory / "generated/host.json").read_bytes()).hexdigest(),
                "factory_sha256": hashlib.sha256(pristine).hexdigest(),
            }
            if not two_stage:
                qualify_cpu(out / ("qemu-" + profile["cpu"]), profile["cpu"],
                            directory, key, public)
                report["qemu"].append(profile["cpu"])
    (out / "qualification.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, help="new directory for ELF/BIN, maps and qualification.json")
    args = parser.parse_args()
    if args.out:
        args.out.mkdir(parents=True)
        qualify(args.out.resolve())
    else:
        with tempfile.TemporaryDirectory() as directory:
            qualify(Path(directory))
