"""Exercise public UFF APIs inside a specific installed wheel environment.

To replay an archived baseline independently, extract the .replay.zip to a
scratch directory and run `python -I compatibility_worker.py replay NATIVE DIR`
from an environment containing the host and tools wheels under qualification.
"""

import hashlib
from importlib.metadata import version
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import uff_image
import uff_release
import uff_update


TRANSACTION = 42
FLOOR = 7
PREVIOUS_FLOOR = 2


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def execute(module, *args, expected=0):
    result = subprocess.run([sys.executable, "-I", "-m", module, *map(str, args)],
                            text=True, capture_output=True, timeout=40)
    require(result.returncode == expected, f"{module} {args}: {result.stdout}{result.stderr}")
    return result.stdout.strip()


def versions():
    prefix = Path(sys.prefix).resolve()
    for module in (uff_image, uff_update, uff_release):
        require(Path(module.__file__).resolve().is_relative_to(prefix),
                f"{module.__name__} was imported outside {prefix}")
    return {part: {"version": execute(module, "--version"),
                   "distribution_version": version(f"universal-boot-{part}")}
            for part, module in (("tools", "uff_image"), ("host", "uff_update"))}


def sign(directory):
    for name in ("release", "image"):
        execute("uff_image", "keygen", "--private", directory / (name + ".pem"),
                "--public", directory / (name + ".sec1"))
    site = {"fleet": "compatibility", "release_keys": {"17": {"public": "release.sec1", "revoked": False}},
            "targets": {}}
    for name, component, product, semver, floor in (
            ("control", 1, 1, "1.4.0+candidate", FLOOR), ("supply", 2, 1, "2.0.0", FLOOR),
            ("previous", 1, 1, "1.0.0+field", PREVIOUS_FLOOR),
            ("wrong-product", 1, 2, "2.1.0", FLOOR)):
        payload = directory / "payload.bin"
        payload.write_bytes(bytes(range(256)) * 39 + name.encode("ascii"))
        execute("uff_image", "pack", "--private", directory / "image.pem", "--input", payload,
                "--output", directory / (name + ".ufi"), "--vendor", 1, "--product", product,
                "--component", component, "--key-id", 1, "--version", semver,
                "--counter", floor, "--link-address", "relocatable")
        if name in ("control", "supply"):
            site["targets"][name] = {"vendor_id": 1, "product_id": 1, "component_id": component,
                                     "keys": {"1": {"public": "image.sec1", "revoked": False}}}
    (directory / "site.json").write_text(json.dumps(site))
    spec = {"fleet": site["fleet"], "sequence": 1, "version": "2.0.0-rc.1", "components": [
        {"name": "control", "image": "control.ufi", "requires": {"supply": ">=2.0.0"}},
        {"name": "supply", "image": "supply.ufi", "requires": {}, "encoding": {"compression": "zlib"}}]}
    (directory / "spec.json").write_text(json.dumps(spec))
    package = directory / "release.ufr"
    execute("uff_release", "build", "--spec", directory / "spec.json", "--key-id", 17,
            "--private", directory / "release.pem", "--deployment", directory / "site.json", "--output", package)
    manifest = json.loads(execute("uff_release", "verify", package, "--deployment", directory / "site.json"))
    return {"sha256": sha256(package), "manifest": manifest,
            "public_key_sha256": {k: sha256(directory / (k + ".sec1")) for k in ("image", "release")}}


def device_argv(native, key, flash, strategy="swap", component=1, app="manual"):
    return list(map(str, (native, "--public-key", key, "--flash", flash, "--strategy", strategy,
                          "--component", component, "--maintenance", "--self-test", app)))


def image_fields(image, key):
    return uff_image.verify_image(image.read_bytes(), key.read_bytes())


def confirmation(client, expected, transaction=None):
    status = client.status()
    result = client.last_result()
    observed = client.query_image()
    require(status["phase"] == "IDLE" and result["result"] == "CONFIRMED", (status, result))
    if transaction is not None:
        require(result["transaction"] == status["transaction"] == transaction, (status, result))
    require(status["security_floor"] == expected["security_counter"], status)
    require(status["confirmed_manifest_digest"] == expected["manifest_digest"], status)
    for field in ("manifest_digest", "payload_digest", "version", "security_counter"):
        require(observed[field] == expected[field], (field, observed, expected))
    return {"image": observed, "security_floor": status["security_floor"], **result}


def install(client, image, transaction):
    ready = client.prepare(image, transaction=transaction)
    require(ready["phase"] == "READY", ready)
    result = client.last_result()
    require(result["transaction"] != transaction or result["result"] != "CONFIRMED",
            "premature upgrade confirmation")
    client.activate(transaction)
    client.reboot(transaction)


def envelope(image):
    raw = image.read_bytes()
    return raw[:int.from_bytes(raw[8:12], "little")]


def negative_cases(native, samples, case):
    flash = case / "direct.nor"
    key = samples / "image.sec1"
    previous = samples / "previous.ufi"
    expected = image_fields(previous, key)
    command = device_argv(native, key, flash, strategy="direct", app="pass")
    with uff_update.open_client(command=command) as client:
        install(client, previous, 1)
        confirmation(client, expected, 1)
        before = sha256(flash)
        damaged = bytearray(envelope(samples / "control.ufi"))
        damaged[-1] ^= 1  # Flip one bit in the UFI1 signature.
        codes = {}
        for name, desc, code in (("product", envelope(samples / "wrong-product.ufi"), -11),
                                 ("signature", bytes(damaged), -10)):
            try:
                client.begin(2, desc)
            except uff_update.DeviceError as error:
                require(error.status == code, (name, error.status))
                codes[name] = code
            else:
                raise AssertionError(f"direct install admitted invalid {name}")
            require(sha256(flash) == before, f"{name} rejection changed persistent storage")
            confirmation(client, expected, 1)
    return {"errors": codes, "unchanged_nor_sha256": before}


def deploy(native, samples, case):
    for name in ("image.sec1", "release.sec1"):
        shutil.copyfile(samples / name, case / name)
    key = case / "image.sec1"
    log = case / "interlock.log"
    site = json.loads((samples / "site.json").read_text())
    site["interlock"] = [sys.executable, "-I", __file__, "interlock", str(log)]
    for name, target in site["targets"].items():
        target["connection"] = {"command": device_argv(native, key, case / (name + ".nor"),
            strategy="copy", component=target["component_id"], app="manual" if name == "supply" else "pass")}
    path = case / "site.json"
    path.write_text(json.dumps(site))
    state = case / "fleet-state.json"
    fleet_args = (samples / "release.ufr", "--deployment", path, "--state", state)
    require(execute("uff_fleet", *fleet_args, expected=3) == "HELD", "deployment bypassed APP confirmation")
    journal = json.loads(state.read_text())
    require(journal["phase"] == "HELD" and journal["nodes"]["control"]["stage"] == "PREPARED", journal)
    # This option belongs to the local model APP. The coordinator has no ACK/confirm opcode.
    site["targets"]["supply"]["connection"]["command"][-1] = "pass"
    path.write_text(json.dumps(site))
    require(execute("uff_fleet", *fleet_args) == "CONFIRMED", "device APP confirmation not observed")
    journal = json.loads(state.read_text())
    require(journal["phase"] == "COMPLETE", journal)
    events = [line.split()[0] for line in log.read_text().splitlines()]
    require(events[0] == "hold" and events[-1] == "release" and events.count("release") == 1, events)
    devices = {}
    versions = set()
    for name, target in site["targets"].items():
        with uff_update.open_client(**target["connection"]) as client:
            versions.add(client.device_info()["boot_version"])
            devices[name] = confirmation(client, image_fields(samples / (name + ".ufi"), key),
                                         journal["nodes"][name]["transaction"])
    require(len(versions) == 1, versions)
    return {"boot_version": versions.pop(), "bundle_sha256": sha256(samples / "release.ufr"),
            "interlock": events, "devices": devices, "rejections": negative_cases(native, samples, case)}


# Each phase below is exercised by a real restart of the candidate Native program.
CHECKPOINTS = ("downloading", "ready", "install-start", "swap-scratch", "swap-primary", "trial", "confirming")


def observe(helper, flash, key, operation="read", strategy=None):
    command = [helper, flash, key, operation]
    if strategy is not None:
        command.append(strategy)
    proc = subprocess.run(command, text=True, capture_output=True, timeout=15)
    require(proc.returncode == 0, f"checkpoint {operation}: {proc.stderr}")
    result = json.loads(proc.stdout)
    result["phase"] = uff_update.PHASES[result.pop("phase_id")]
    return result


def capture(native, helper, samples, transaction=TRANSACTION):
    key = samples / "image.sec1"
    flash = samples / "capture.nor"
    previous = samples / "previous.ufi"
    image = samples / "control.ufi"
    with uff_update.open_client(command=device_argv(native, key, flash, app="pass")) as client:
        install(client, previous, 1)
        confirmation(client, image_fields(previous, key), 1)
    records = []

    def save(label, journal, wire=None):
        snapshot = samples / (label + ".nor")
        # The process which advanced this medium has already exited. A second
        # historical reader must reopen exactly this file, with no journal writes.
        digest = sha256(snapshot)
        readback = observe(helper, snapshot, key)
        require(journal == readback and digest == sha256(snapshot), (journal, readback))
        require(readback["transaction"] == transaction and readback["security_floor"] == PREVIOUS_FLOOR,
                (label, readback))
        if wire is not None:
            for field in ("phase", "committed", "transaction", "install_offset", "attempts", "security_floor"):
                require(readback[field] == wire[field], (label, field, wire, readback))
            require(readback["received"] == wire["committed"], readback)
        records.append({"checkpoint": label, "status": wire if wire is not None else journal,
                        "durable_status": readback, "file": snapshot.name, "sha256": digest})

    with uff_update.open_client(command=device_argv(native, key, flash)) as client:
        client.begin(transaction, envelope(image))
        raw = image.read_bytes()
        chunk = client.capabilities()["max_chunk"]
        for start in range(0, 4096, chunk):
            client.write(transaction, start, raw[start:min(4096, start + chunk)])
        ack = client.write(transaction, 4096, raw[4096:4355])
        require(ack == {"committed": 4096, "received": 4355}, ack)
        live = client.status()
    require(live["phase"] == "DOWNLOADING", live)
    downloading = samples / "downloading.nor"
    shutil.copyfile(flash, downloading)
    save("downloading", observe(helper, downloading, key), live)
    with uff_update.open_client(command=device_argv(native, key, flash)) as client:
        live = client.prepare(image, transaction=transaction)
    require(live["phase"] == "READY", live)
    ready = samples / "ready.nor"
    shutil.copyfile(flash, ready)
    save("ready", observe(helper, ready, key), live)

    # Starting with byte-identical READY media, use the archived core and
    # Native layout. Each process performs just one specified operation and
    # exits. The stock Native service otherwise advances Swap continuously.
    for label, base, operation, phase, step in (
            ("install-start", "ready", "activate", "INSTALLING", 0),
            ("swap-scratch", "install-start", "step", "INSTALLING", 1),
            ("swap-primary", "swap-scratch", "step", "INSTALLING", 2),
            ("trial", "swap-primary", "trial", "TRIAL", 0),
            ("confirming", "swap-primary", "confirm-intent", "CONFIRMING", 0)):
        snapshot = samples / (label + ".nor")
        shutil.copyfile(samples / (base + ".nor"), snapshot)
        journal = observe(helper, snapshot, key, operation)
        require((journal["phase"], journal["swap_step"]) == (phase, step), (label, journal))
        if phase == "INSTALLING":
            require(journal["install_offset"] == 0 and journal["attempts"] == 0, journal)
        else:
            require(journal["attempts"] == 1, journal)
        save(label, journal)
    return records


def replay(native, samples, transaction=TRANSACTION):
    key = samples / "image.sec1"
    image = samples / "control.ufi"
    expected = image_fields(image, key)
    records = json.loads((samples / "capture.json").read_text())["snapshots"]
    labels = tuple(entry["checkpoint"] for entry in records)
    require(labels == CHECKPOINTS, labels)
    results = []
    for entry in records:
        label = entry["checkpoint"]
        before = entry["status"]
        phase = before["phase"]
        source = samples / (label + ".nor")
        require(sha256(source) == entry["sha256"], f"damaged baseline snapshot {label}")
        with tempfile.TemporaryDirectory() as temp:
            flash = Path(temp) / "flash.nor"
            shutil.copyfile(source, flash)
            with uff_update.open_client(command=device_argv(native, key, flash)) as client:
                live = client.status()
                boot = client.device_info()["boot_version"]
                require(live["transaction"] == before["transaction"] == transaction and
                        live["manifest_digest"] == expected["manifest_digest"], live)
                if phase == "CONFIRMING":
                    # Open drains the already-authorized confirm before the APP runs.
                    confirmation(client, expected, transaction)
                else:
                    require(live["security_floor"] == PREVIOUS_FLOOR, live)
                    if phase in ("DOWNLOADING", "READY"):
                        require(live["phase"] == phase and
                                live["received"] == live["committed"] == before["committed"], live)
                        require(client.prepare(image, transaction=transaction)["phase"] == "READY", phase)
                        client.activate(transaction)
                    else:
                        require(live["phase"] == "TRIAL" and live["attempts"] == before["attempts"] + 1, live)
            with uff_update.open_client(command=device_argv(native, key, flash, app="pass")) as client:
                confirmed = confirmation(client, expected, transaction)
        results.append({"checkpoint": label, "boot_version": boot, "snapshot_sha256": entry["sha256"],
                        "captured": before, "durable_at_capture": entry["durable_status"],
                        "after_restart": live, "confirmation": confirmed})
    return results


if __name__ == "__main__":
    op, *argv = sys.argv[1:]
    if op == "interlock":
        log, verb, fleet, digest = argv
        with open(log, "a", encoding="ascii") as output:
            output.write(f"{verb} {fleet} {digest}\n")
    else:
        operations = {"versions": versions, "sign": sign, "deploy": deploy, "capture": capture, "replay": replay}
        print(json.dumps(operations[op](*map(Path, argv)), sort_keys=True))
