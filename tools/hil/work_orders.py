"""Read-only station worksheets for the two reference MCU assemblies."""

# RM0008 §7.3.10 and RM0090 §7.3.21. Other flags may also latch on restart.
RCC_CSR = {
    "stm32f103rbt6": (0x40021024, 1 << 27),
    "stm32f407vgt6": (0x40023874, (1 << 27) | (1 << 25)),
}


def orders(profile, image_size):
    strategy, partitions = profile["strategy"], profile["partitions"]
    slot = "primary" if strategy == "direct" else "secondary"
    offset, capacity = partitions[slot]
    base = profile["flash_base"]
    edges = [b - offset for b in profile["sector_boundaries"] if offset < b <= offset + capacity]
    slot_base = base + offset
    unit = profile["program_unit"]
    marker_offset = ((20 + 512 + unit - 1) // unit) * unit  # UFS1 body, rotation at record zero.
    marker_size = ((4 + unit - 1) // unit) * unit
    payload = profile["envelope_size"]
    trial_window = [[base + partitions["primary"][0] + payload, image_size - payload]]

    def app(name, case, expect, regions, operation, windows, trigger):
        return dict(id=name, domain="app", case=case, expect=expect, regions=regions,
                    operation=operation, address_windows=windows, trigger=trigger)

    rows = [
        app("download-erase", "download-start", "confirmed", [slot], "sector-erase", [[slot_base, edges[0]]],
            "Inside the first target sector erase before a durable download checkpoint."),
        app("download-program", "download-start", "confirmed", [slot], "flash-program",
            [[slot_base, min(image_size, edges[0])]],
            "Inside the first sector image programming window before a durable checkpoint."),
        app("state-marker", "state-marker", "confirmed", ["state0", "state1"], "flash-program",
            [[base + partitions[p][0] + marker_offset, marker_size] for p in ("state0", "state1")],
            "During commit-marker programming for an active update. Preserve the target address and trace."),
    ]
    if edges[0] < image_size:
        rows.append(app("download-checkpoint", "download-checkpoint", "confirmed", [slot], "flash-program",
                        [[slot_base + edges[0], min(edges[1], image_size) - edges[0]]],
                        "After the first durable sector checkpoint, during the next sector write."))
    if strategy == "direct":
        rows.append(app("direct-rescue-reinstall", "trial", "recovery", ["primary"], "instruction-fetch", trial_window,
                        "Use a signed non-confirming APP. Cut during trial, exhaust attempts, "
                        "then reinstall the known-good factory APP in a new transaction through UART."))
    if strategy == "swap":
        for name, region, trigger in (
                ("swap-save", "scratch", "Saving the old primary sector to scratch."),
                ("swap-install", "primary", "Copying the candidate sector from secondary to primary."),
                ("swap-restore", "secondary", "Restoring the saved old sector from scratch to secondary.")):
            begin, length = partitions[region]
            rows.append(app(name, "swap-copy", "confirmed", [region], "flash-program", [[base + begin, length]], trigger))
        rows.append(app("swap-restore-old", "trial", "rolled-back", ["primary"], "instruction-fetch", trial_window,
                        "Use a signed non-confirming APP. Cut during trial, then let the watchdog "
                        "exhaust its attempt budget and verify the old manifest."))
    if "root_floor" in partitions:
        # These observations belong to the independent Stage 0 SWD/trace fixture.
        # UART GET_STATUS only describes the Stage 1-managed APP transaction.
        for name, regions, trigger, outcome in (
                ("stage1-reject", ["stage1_staging", "stage1a", "stage1b"],
                 "Present a candidate with an invalid signature, request physical Stage 1 service.",
                 "Both bank readbacks match baseline and the previously trusted bank executes."),
                ("stage1-copy", ["stage1_staging", "stage1a", "stage1b"],
                 "Pulse VDD during a valid staged update of the inactive executable bank.",
                 "The prior bank remains authenticated. Retrying the authorized install restores the candidate."),
                ("stage1-trial", ["root_state0", "root_state1", "stage1a", "stage1b"],
                 "Pulse VDD after persisting an attempt with a signed non-confirming Stage 1.",
                 "After the remaining attempts, VTOR identifies the authenticated old bank."),
                ("stage1-floor", ["root_state0", "root_state1", "root_floor"],
                 "Use a signed counter at least two above baseline and within the floor capacity in bytes. "
                 "Pulse VDD after confirmation intent, during an intermediate frontier byte program.",
                 "Recovery completes the candidate confirmation. The counter is monotonic and matches its signed value.")):
            rows.append(dict(id=name, domain="stage0", regions=regions, trigger=trigger, expect=outcome))
    return rows
