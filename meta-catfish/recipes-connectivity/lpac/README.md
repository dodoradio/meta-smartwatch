# Catshark lpac APDU experiment

This device append adds `driver_apdu_catshark.so` and packages it with the
`catshark-lpac` inventory wrapper as `lpac-catshark`. The generic lpac Binder
backend is unchanged. No downloaded profile or working APDU connection is
claimed by this source change.

The stock TicLpa app uses a host-side LPA over TelephonyManager APDUs. Static
inspection of this watch's framework bytecode confirms its legacy logical
channel call sends P2=-1 through to HIDL. The existing lpac backend sends0.
The new backend selects only slot1 and the standard ISD-R AID, uses P2=-1,
registers both callbacks and validates response code/type/serial and bounded
embedded strings. Discovery, registration and each APDU wait have15s deadlines.
Response ACKs are handled separately from final replies. Logs contain fixed
messages and numeric status only.

## Build and first device gate

Build `MACHINE=catfish bitbake lpac`. Install the resulting `lpac` and
`lpac-catshark` packages with their generated runtime dependencies. The wrapper
requires Python core, fcntl and JSON packages. An image rebuild is unnecessary.

Run as root:

```sh
catshark-lpac chip-info
catshark-lpac profiles
```

Run the second command only after the first succeeds. Output is restricted to
EID byte count or profile count; identifiers and raw lpac output are withheld.
The wrapper rejects other running lpac/vendor-LPA clients, locks itself, stops
oFono if it was active, then restores that prior active state on exit. Radio
callback ownership is exclusive: do not start another radio/LPA client during
a query. SIGKILL and power loss cannot be trapped; verify oFono after either.

The gate is successful queries, clean owned-channel closure, restored oFono
and repeatability. A timeout/unknown cleanup is failure even if the higher
level query returned success. On failure inspect the numeric diagnostics and
service state; do not automatically retry or restart the radio.

## Explicit diagnostic controls

`LPAC_CATSHARK_P2` accepts -1 or0..255; default -1 matches the verified stock
framework. P2=0 is available only for a deliberately chosen comparison.

The stock reader sends a basic-channel terminal-capability APDU before opening
ISD-R. It is disabled by default. After separate approval, the explicit
`--terminal-capability` flag sends CLA80/INSAA/P1=0/P2=0/P3=5/dataA903830107 and
requires SW9000 before proceeding. This may change card state; it is not a
read-only option. No channel1/2 closing or SIM-power workaround is copied.
The driver closes only its own allocated channel. A broken transport can make
closure impossible; diagnostics report this instead of claiming cleanup.

Direct backend selection is `LPAC_APDU=catshark`. The wrapper intentionally
exposes no download, enable, disable, delete or reset command. Direct use of
lpac can perform those operations; it is outside this inventory gate and must
not be substituted into the on-watch experiment without separate authorization.

For future HTTPS use explicitly enable certificate and hostname verification
and supply the dedicated GSMA trust store. The wrapper sets
`LPAC_HTTP_SSL_VERIFY=1`; its current inventory commands use no HTTPS. The
pinned lpac default permits TLS verification to be disabled when no trust store
is supplied, so do not rely on implicit defaults during future provisioning.

## Host checks

Run `python3 files/test_wrapper.py` and the driver test runner under
`files/tests/`. Wrapper tests cover service restoration, signals/timeouts,
exclusive ownership, sanitized output and cleanup failures. Driver tests use
an isolated fake transport; a host pass does not prove target ABI or card access.
The device proof gate remains required after Dodo builds the package.

The design and implementation are agent work reviewed by Dodo. Original stock
bytecode and decompiled source stay private in the session's work directory;
the implementation uses the documented HIDL interface and distilled behavior.

## Split allocation/selection diagnostic (r2)

`catshark-lpac --split-select chip-info` uses the same wrapper safeguards but
requests an empty-AID channel first. It logs the allocated channel, sends
SELECT-by-AID for ISD-R on that owned channel (P2=0/FCI), and logs only status
words. SW61xx is followed by at most four GET RESPONSE commands. Other than
SW9000 after this sequence, selection fails and the owned channel is closed.
Transport failure can prevent cleanup and is reported. The flag cannot be
combined with terminal capability. It defaults off and is not an automatic
fallback after a failed ordinary query. Channel allocation above19 is closed
and rejected because its CLA encoding is unsupported.

For the device gate, first use numeric tracing to compare the encoded normal
open AID to the public expected ISD-R bytes, printing only a match boolean.
Then run one explicit split-select query. Distinguish allocation failure from
SELECT failure; if selection succeeds, require successful chip-info, profile
inventory and oFono recovery before claiming usable lpac access. Target build
and actual behavior remain unproved until this gate runs.

## Basic-channel EID diagnostic (r3)

`catshark-lpac basic-eid` invokes the driver's fixed `basic-eid` entrypoint.
It borrows the radio callbacks through the usual wrapper, but never calls
logical-channel open/close or SELECT. It sends only the pinned lpac GetEID
payload through basic-channel STORE DATA, followed by at most four GET RESPONSE
commands when SW61xx requests continuation. No terminal capability is sent;
initialization flags are rejected for this command. There is no general raw
basic-APDU command.

Request: header80E29100, data BF3E035C015A, following es10c_get_eid and the
last-fragment request builder in the pinned lpac source. Response accumulation
is bounded512bytes. Only final SW9000 plus the exact canonical BF3E/5A response
containing16bytes of decimal-BCD EID is accepted. Status-only success or other
payload shapes fail. Output is exactly an EID byte count, with status words
on stderr; the EID value is never printed. Unexpected response shapes are a
failed diagnostic, not evidence that no eUICC exists.

This is an explicitly requested read query to whichever application is already
selected on the basic channel. It does not establish beforehand that ISD-R
is selected. Success would demonstrate usable GetEID access in that context;
failure must be interpreted using its measured status. Build `bitbake lpac`
and install lpac/lpac-catshark r3 before running the device gate.
