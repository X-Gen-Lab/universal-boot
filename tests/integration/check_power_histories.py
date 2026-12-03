"""Check the executed GoogleTest histories and measured phase counts before publication."""

import argparse
from pathlib import Path
import xml.etree.ElementTree as ET


SUITE = "StrictNor/RepeatedPowerLoss"
CONFIRM = "LostCounterAcknowledgementCompletesExactlyOnce"
RETRY = "ExhaustedTrialRevertsOrReinstallsThroughRecovery"
PHASES = ("idle", "download", "ready", "install", "trial", "revert", "confirm", "recovery")
DIRECT, COPY, SWAP, XIP = range(4)
CASES = {f"{route}/{strategy}": (route, strategy)
         for route in (CONFIRM, RETRY) for strategy in (DIRECT, COPY, SWAP, XIP)}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def count(fields, name):
    value = fields.get(name, "")
    require(value.isascii() and value.isdecimal(), f"missing or invalid count {name}")
    return int(value)


def measured(case, route, strategy):
    fields = {}
    for prop in case.findall("./properties/property"):
        name, value = prop.get("name"), prop.get("value")
        require(name and value is not None and name not in fields, f"duplicate or incomplete property {name}")
        fields[name] = value
    cuts = {phase: count(fields, f"flash_cuts_{phase}") for phase in PHASES}
    total = count(fields, "flash_cuts")
    require(total == sum(cuts.values()), "phase cuts disagree with total")
    required = {"idle", "download", "ready", "trial"}
    if strategy in (COPY, SWAP):
        required.add("install")
    if route == CONFIRM:
        required.add("confirm")
    if route == RETRY and strategy == SWAP:
        required.add("revert")
    require(all(cuts[p] >= 2 for p in required), "missing repeated cuts in an exercised phase")
    if strategy in (DIRECT, XIP):
        require(cuts["install"] == 0, "impossible copying step for this strategy")
    if strategy != SWAP or route != RETRY:
        require(cuts["revert"] == 0, "impossible reverse swap for this history")

    reverted = route == RETRY and strategy in (SWAP, XIP)
    reinstalled = route == RETRY and strategy in (DIRECT, COPY)
    losses = count(fields, "counter_ack_losses")
    require(losses == int(route == CONFIRM), "incorrect irreversible-counter acknowledgement loss count")
    require(count(fields, "counter_advances") == int(not reverted), "incorrect number of counter advances")
    require(count(fields, "security_floor") == (1 if reverted else 2), "incorrect final security floor")
    require(fields.get("final_phase") == "idle", "transaction did not settle")
    require(fields.get("final_result") == ("rolled_back" if reverted else "confirmed"), "incorrect final result")
    require(count(fields, "final_transaction") == (3 if reinstalled else 2), "incorrect final transaction")
    seed = count(fields, "seed")
    require(0 < seed <= 0xffffffff, "seed is outside the firmware test harness range")
    return seed, total, losses


def verify(path):
    root = ET.parse(path).getroot()
    suites = root.findall("testsuite")
    require(root.tag == "testsuites" and len(suites) == 1 and suites[0].get("name") == SUITE,
            "expected the repeated power-loss test suite")
    suite = suites[0]
    for node in (root, suite):
        require(count(node.attrib, "tests") == len(CASES), "expected both histories for all four strategies")
        require(all(count(node.attrib, key) == 0 for key in ("failures", "disabled", "errors")),
                "report contains unsuccessful or disabled tests")
    require(count(suite.attrib, "skipped") == 0, "report contains skipped tests")
    if "skipped" in root.attrib:
        require(count(root.attrib, "skipped") == 0, "report contains skipped tests")
    require(all(root.find(f".//{tag}") is None for tag in ("failure", "error", "skipped")),
            "a reported case was skipped or failed")
    require(len(list(root.iter("testcase"))) == len(CASES), "incorrect number of testcase records")

    remaining = dict(CASES)
    seeds = set()
    cuts = losses = 0
    for case in suite.findall("testcase"):
        name = case.get("name")
        require(name in remaining, f"unexpected or repeated history {name}")
        route, strategy = remaining.pop(name)
        require(case.get("classname") == SUITE and case.get("value_param") == str(strategy),
                f"history {name} has an inconsistent strategy")
        require(case.get("status") == "run" and case.get("result") == "completed", f"history {name} did not run")
        try:
            seed, observed, lost = measured(case, route, strategy)
        except ValueError as error:
            raise ValueError(f"{name}: {error}") from error
        require(seed not in seeds, f"history {name} reused seed {seed}")
        seeds.add(seed)
        cuts += observed
        losses += lost
    require(not remaining, f"missing histories {', '.join(sorted(remaining))}")
    return len(seeds), cuts, losses


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("xml", type=Path)
    args = parser.parse_args()
    try:
        cases, cuts, losses = verify(args.xml)
    except (OSError, ValueError, ET.ParseError) as error:
        parser.exit(1, f"{args.xml}: {error}\n")
    print(f"{cases} histories passed with {cuts} flash power cuts and {losses} counter acknowledgement losses")
