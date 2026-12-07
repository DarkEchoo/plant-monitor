# Michael's Prompt Log — CS370 Plant Monitor

This is a record of some of the main things I worked on with Claude Code for our plant-monitor project. I picked examples where I had to test something, fix a problem, review Jesse's work, or make a decision about what Claude was suggesting.

The prompts below are summaries of what I asked Claude, not exact quotes from the transcripts.

## Episode 1 — Simplifying the Hub Design (PR #21)

**What I asked Claude:**

I asked Claude to help plan the hub and how the sensor processes would send readings to it. I also wanted to make sure we had a way to tell if readings went missing during our 48-hour test.

**What happened:**

Claude originally came up with a bigger design than I thought we needed. It wanted random run IDs for each capture process, two new storage record types, and a queue that could hold 32 readings and resend them if the hub was down.

I thought this was adding too much to the project, especially since we were getting closer to the soak test.

**What I decided:**

I told Claude to keep things simple. We didn't need a perfect system that never lost data, but we did need to know when readings were missing.

Claude revised the plan and removed the extra run IDs, storage records, and resend queue. Instead, we used sequence numbers and timing gaps to help identify missing readings.

We accepted that readings could be lost while the hub was down, which would be around 6 light readings and 1 soil reading per minute.

**What I learned:**

Claude's original plan wasn't necessarily wrong, but it was more complicated than what we needed. I learned that I could push back on its suggestions and make it simplify things instead of accepting everything it recommended.

**Evidence:** PR #21, `docs/design.md`, and transcript `45b1402b` (November 30).

## Episode 2 — Storage Recovery (PR #27)

**What I asked Claude:**

I wanted to make sure the hub could recover if it crashed or if part of the storage log became damaged. I asked Claude to add recovery so the hub could restart using its existing log, add tests, and make sure we weren't losing valid saved readings.

**What happened:**

Claude helped add tests for incomplete and damaged records. We tested whether the hub could restart, recover the good records, and keep saving new readings.

During one of our tests on the actual Pi, we killed the hub using `SIGKILL`. The hub had already accepted 7 readings that were still in its batch, so they weren't saved when the program crashed. When the hub restarted, it reused those sequence numbers.

The storage recovery itself worked, but this showed that some readings could still be lost.

**What I decided:**

I wanted to make sure we didn't claim that every reading would survive a crash. We documented what the system could actually recover and tested those cases instead of assuming everything was safe.

**What I learned:**

A program can restart without any problems and still lose some of its data. We needed to check the storage log and understand what happens to readings that are still waiting to be written.

**Evidence:** PR #27, `docs/reviews/M4-storage-recovery-hardware-results.md`, and transcript `e2749ff6`.

## Episode 3 — Testing the Real Sensors

**What I asked Claude:**

I wanted to test both sensors on my Raspberry Pi and figure out what the readings meant for my plant. I also wanted to see how the soil sensor reacted when I took it out of the soil and watered the plant.

**What happened:**

Both sensors worked over I2C and gave readings. The moisture sensor was around 850 while in the soil and around 322 in the air.

When I watered the plant, the reading stayed around 850 instead of changing much. That wasn't really what I expected.

**What I decided:**

Instead of making up a dry-soil threshold, I wanted to document the readings we actually got. We left that part of the calibration unfinished rather than pretending the sensor was fully calibrated.

**What I learned:**

Just because a sensor gives numbers doesn't mean those numbers automatically tell us everything we need. Testing the actual hardware was important because software tests couldn't show us how the sensor reacted in my plant.

**Evidence:** `docs/reviews/M4-sensor-calibration-results.md` and transcript `45649f7d` (December 3).

## Episode 4 — Soak Recorder and Report (PRs #28–29)

**What I asked Claude:**

I wanted a way to prove that our plant monitor could run for 48 hours without someone watching it. I asked Claude to help build a recorder that checked the processes and a report that could tell us if anything went wrong.

**What happened:**

We made a recorder that checked the running processes every minute, including memory usage and event counts. We also made a report that compared the sensor logs with what the hub actually stored.

Our earlier design said we could use Python for the recorder, but Claude pointed out that reading `/proc` was an operating system mechanism that our `CLAUDE.md` required us to implement in C. I agreed, and we wrote the recorder in C.

Later, on December 3, we used the report during a live test on the Pi where we killed the hub on purpose. The hub had accepted a soil reading but got killed about 0.25 seconds later, before saving it.

The storage dump still passed because the saved file itself was fine, but our report caught the missing reading. The hub had accepted 15 readings and only 14 were stored.

**What I decided:**

I wanted the report to identify readings that weren't stored, even if it couldn't always tell us exactly why they were missing. That seemed better than saying everything worked just because the capture process sent the reading.

**What I learned:**

Sending data and saving data aren't the same thing. Comparing logs from different processes helped us find problems that wouldn't have shown up by checking only the storage file.

**Evidence:** PRs #28–29, transcript `9364ce94`, and the December 3 live Pi test in transcript `14135352`.

## Episode 5 — Reviewing Jesse's Supervisor (PRs #32–33)

**What I asked Claude:**

Jesse was working on the supervisor and heartbeat system. I wanted Claude to help me review his PRs and make sure the supervisor could detect crashes, restart programs, and handle processes that stopped responding.

**What happened:**

We tested Jesse's supervisor with both real sensors on my Pi. We killed the light capture and the hub using `SIGKILL`, and used `SIGSTOP` to simulate the soil capture getting stuck.

The supervisor restarted the crashed processes after a one-second delay. It also detected the stopped soil capture as hung after about 30 seconds, killed it, and restarted it. After that, we let everything run for another 10 minutes and stopped it cleanly. This was the same test where our report caught the lost soil reading from Episode 4.

The reviews I had Claude do also found some things that needed changes, and I took them to Jesse.

On PR #32, I asked Jesse to fix a Makefile merge conflict and outdated hub instructions. I also wanted the `hub:last:once` setting removed before the soak so the hub could restart when needed. Jesse fixed the Makefile and instructions, and I removed that setting later in my own PR #35.

On PR #33, I requested two more changes. An invalid `--heartbeat-fd` needed to exit with code 2 instead of 1, and the heartbeat pipe error messages needed `mono_ns` timestamps. Jesse fixed both issues and added tests.

**What I decided:**

I didn't want to approve the supervisor changes without testing them with our real hardware.

For PR #33, I waited until Jesse made the changes and we reran all four checks on the Pi before approving it.

**What I learned:**

Reviewing Jesse's work helped me understand how his supervisor interacted with my hub and storage code. I also learned that reviewing a PR means checking the behavior and asking for changes when something doesn't match what the system needs.

**Evidence:** PRs #32–33, Jesse's fix commit `54f0a1d`, and transcripts `c46d8883`, `14135352`, and `9df1de24`.

## Episode 6 — Fixing a Hub Heartbeat Test (PR #34)

**What I asked Claude:**

I wanted to add heartbeats to the hub using the shared heartbeat code Jesse had already written. I asked Claude to add tests and run all four of our normal checks on the actual Pi before opening a PR.

**What happened:**

The first full run on the Pi failed during `make memcheck`.

The problem was a test that Claude had written earlier in the same session. It assumed the hub's second heartbeat would always happen at least 10 seconds after the first heartbeat.

The hub actually schedules its heartbeats using a time recorded before its startup disk synchronization. When that synchronization is slower, especially under Valgrind, the gap between the first two heartbeats can be a little shorter than 10 seconds.

The heartbeat behavior was still correct. The test was checking the wrong assumption.

Claude fixed the test to match the actual heartbeat schedule and reran all four checks in a fresh folder. Everything passed.

**What I decided:**

I didn't personally stop Claude and tell it how to fix this one. The part I controlled was requiring all four checks to run on the actual Pi before opening the PR.

That ended up catching a problem in a test Claude had written. It wouldn't have shown up in a normal `make test` run.

**What I learned:**

A failing test doesn't always mean the actual program is broken. Sometimes the test is wrong, especially when timing is involved. It also showed me why running all the checks was important instead of just trusting the tests Claude wrote.

**Evidence:** PR #34, transcript `e26720b9`, and `docs/reviews/M4-hub-heartbeat-agent-review.md`.

## Episode 7 — Systemd Testing and Changing the Plan (PRs #35–37)

**What I asked Claude:**

I wanted to get systemd working on my Pi so the plant monitor could start automatically after a reboot and recover if the supervisor crashed. I also wanted to make sure the service would be ready for our 48-hour soak.

**What happened:**

Most of our tests passed, but two of the original requirements in the README didn't match what our system actually did.

The first problem was that when the supervisor crashed, systemd could kill the hub before it exited cleanly.

The second problem was that some readings lost inside a stopped hub didn't create a `hub_drop` message, even though our soak report could tell that those readings weren't stored.

Before deciding what to change, I asked Claude for its recommendation and the tradeoffs. It recommended keeping `KillMode=mixed` and fixing the README wording instead of changing the service behavior.

**What I decided:**

I talked it over with Jesse on Discord, and we agreed to keep `KillMode=mixed`.

We documented the risk and updated the README so its requirements matched what our design could actually guarantee. We also kept the original failed results instead of hiding them.

**What I learned:**

Sometimes a test fails because the requirement doesn't match the actual design. I also learned that changing something right before a big test can create more problems, so we needed to think about whether the change was really necessary.

**Evidence:** PRs #35–37, transcript `ac8537b2`, and `docs/reviews/M4-systemd-service-pi-results.md`.

## Episode 8 — Debugging the Raspberry Pi Setup

**What I asked Claude:**

I wanted to finish testing systemd on the actual Pi. That included checking whether everything started after a reboot, whether the sensors worked without Wi-Fi, and whether our test logs were being saved correctly.

**What happened:**

We rebooted the Pi and confirmed that systemd started everything again. The hub recovered its 13 saved records, and the hub and both captures sent their first heartbeats within 58 ms.

We also turned Wi-Fi off for five minutes and verified that both sensors kept recording while the network was disconnected. The light sensor logged 30 readings and the soil sensor logged 5, and all of them were valid and saved by the hub.

Claude gave me a command that checked whether the programs were stopped using `pgrep -f "build/plant-"`. I noticed that pattern could also match the SSH command running the check, which could give us the wrong result.

I asked Claude to fix it, and it changed the command to use `pgrep -x` with the exact process names.

We also had an issue when setting up persistent system logs. Claude's instructions said a folder should appear under `/var/log/journal`, but nothing showed up.

I asked Claude to check before we continued. It turned out journald was still writing to memory. Running `journalctl --flush` fixed it, and we confirmed the logs were finally saving to disk.

**What I decided:**

I wanted to see the actual output from the Pi instead of assuming the commands worked.

When something didn't match what Claude said should happen, I asked it to check the problem before moving on. That helped us fix the process check and persistent logging.

**What I learned:**

Claude's commands aren't always correct, even when they look fine. The `pgrep` problem was a good example of why I needed to read the commands and check the results.

The journald issue also showed me that a configuration can look correct without actually doing what we wanted.

**Evidence:** Transcript `ac8537b2` (December 4) and the evidence folder on my Pi at `~/plant-monitor-evidence/systemd-reboot-wifi-20261204/`.

## Episode 9 — The 50-Hour Soak and Fault Injection (PR #39)

**What I asked Claude:**

I wanted to finish our 48-hour soak, check the recorded evidence, inject a fault, and make sure everything recovered correctly before generating the final report.

**What happened:**

The recorder ran for 50 hours, 15 minutes, and 17 seconds. It collected 3,017 samples with no missed samples.

The system stored 18,108 light readings and 3,018 soil readings. The final report didn't find any missing stored readings.

The repository didn't actually specify which fault we should inject. Claude gave me a few options and recommended pausing the light capture using `SIGSTOP`.

I chose to use `kill -9` on the light capture instead because I wanted to test what happened when the process actually crashed.

By the time I checked on the soak, the original 48 hours had already passed. We injected the fault at 6:15 PM on December 6 while the same soak was still running.

The supervisor detected the crash and restarted the light capture. The sensor started sending readings again.

**What I decided:**

I wanted to let the Pi run for at least another hour after the fault to make sure the light sensor stayed working.

I also wanted our results doc to show the real time of the fault instead of making it look like it happened earlier.

When we were finished, we stopped the recorder first and then stopped the service.

Before opening the PR, we had a separate review agent check the results against the raw logs. It found that the document said our checksum list covered files that weren't actually included. We corrected that before opening the PR for Jesse to review.

**What I learned:**

This was probably the most useful test because it showed that our plant monitor could actually run on its own for more than two days.

It also showed that our supervisor could recover from a crashed sensor without us manually restarting everything. Keeping the actual evidence and being accurate about the fault time was important too.

**Evidence:** PR #39, transcript `c0aae7a2`, `docs/reviews/M4-48h-soak-pi-results.md`, the final soak report, and the fault-injection note.

## Final Thoughts

Using Claude Code helped me a lot with writing code, making tests, and figuring out problems from the logs. But I learned that I couldn't just assume everything Claude said was right.

There were times when Claude suggested a design that was too complicated, wrote a test with a bad timing assumption, or gave me a command that didn't check what we actually needed.

A lot of the important problems only showed up when we tested things on the Raspberry Pi. I think the biggest thing I learned was to check the results and understand why something worked or failed instead of just accepting whatever Claude generated.
