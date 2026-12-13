# Catshark LPA development bridge

This experimental CLI owns Qualcomm LPA 1.0 response/indication callbacks and
forwards modem HTTP requests to one explicitly allowed HTTPS host. `listen`
remains passive. The explicit `download` command implements installation and
interactive consent, but sends no enable, disable, delete or eUICC reset request.
The separate `catshark-lpa-probe` remains the read-only EID/profile
diagnostic. Neither tool is a production eSIM manager.

The live IUimLpa interface hash matched the reference definitions:
`4ce1496dcb6daad3b615965d95b3fb2c4de218db37c94dacb9c37a5b2629182c`.
Definitions and implementation were inspected under
[Qualcomm telephony interfaces](https://github.com/iscle/vendor_qcom_proprietary/tree/master/commonsys-intf/telephony/interfaces/hal/lpa/1.0)
and the sibling `qcril-hal/modules/lpa/src/LpaService.cpp`.

## Build and run

Build with `MACHINE=catfish bitbake catshark-lpa-dev`. This does not add it to
the image. To register the passive client on the watch as root:

```sh
catshark-lpa-dev listen server.example /path/to/trusted-ca.pem
```

Only one LPA client should own the callbacks at a time. Do not run the probe
concurrently. Both response and indication callback objects are mandatory:
the initial probe's null indication callback crashed this vendor rild.
The listener stays idle until the modem sends a request; starting it is not
a provisioning test. Ctrl-C exits, waiting for an active HTTP request to finish.

The worker runs outside the Binder loop. The completion carries the original
HTTP token, binary payload and response headers. A matched successful vendor
acknowledgement releases the transaction. Duplicate/overlapping tokens,
malformed buffers, service death or missing acknowledgements stop the bridge.
The session is bounded to 64 HTTP transactions, 64 headers and 1 MiB payloads.

HTTPS verifies the supplied CA and server hostname. Redirects, embedded URL
credentials, plain HTTP and requests to another host are rejected. No ambient
HTTP proxy is used. HTTP 200 maps to vendor success; other status codes and
transport errors return failure with no partial response body. These mappings
are development policy and need confirmation during real provisioning.
In passive mode consent/progress callbacks are reported but never acted on. URLs, activation
codes, headers, EIDs, profile names and payloads are not logged.

## Local tests

On a Linux host with GCC, curl development headers/library, OpenSSL CLI and
Python 3:

```sh
python3 files/run-host-tests.py
```

The runner builds the exact transport/decoder modules into a temporary host
library. The tests generate a temporary certificate and key, start a loopback
HTTPS server, and validate binary payload/header forwarding, token matching,
HTTP errors, redirects, TLS trust/hostname failures, disconnects, timeouts,
response-size limits and malformed HIDL buffer sequences. No watch or external
server is contacted. The test key is ephemeral and must never be deployed.
Runner options allow staged curl headers and a relocated native OpenSSL CLI.

These host tests cover the decoder and HTTP exchange. Target compilation
and a fake HIDL peer round trip require separate verification. A successful
carrier download and inventory check will be required to prove the full path
later.

On 2026-12-12 Dodo built revision r2, and the agent verified seven isolated
on-watch cases: success, HTTP error, rejected redirect, untrusted certificate,
hostname mismatch, incorrect acknowledgement and missing acknowledgement.
The fake peer checked binary response bytes, retained headers and the original
token; matching acknowledgements completed the normal/failure transactions.
Incorrect or missing acknowledgements made the bridge exit nonzero.
The real rild/oFono services and /ril_0 remained available. No profiles were
changed. Together with the 20 passing host tests, this proves the mock HTTP
path; it does not prove carrier provisioning, consent handling or real download
progress. The transient test server, tunnel and fake peers were stopped.

## Fake HIDL peer test (after target build)

The package also installs `catshark-lpa-mock`. It registers only
`IUimLpa/CatsharkLpaMock`, never `UimLpa0`, and sends one synthetic HTTP
indication. Registration failure stops the test; do not replace the real
service or relax service-manager policy to get past a refusal.

Run `files/serve-mock.py` on a host reachable from the watch, with an ephemeral
test certificate/key whose SAN matches that host. For example:

```sh
python3 files/serve-mock.py --bind 127.0.0.1 --cert mock.pem --key mock.key
```

Use SSH forwarding or an explicitly selected reachable bind address when
the server and watch are on different machines. Copy only the certificate
to the watch. The watch clock must be within the certificate validity period;
the live watch previously reported 2025 and must not be assumed correct.
Never disable certificate verification to compensate for a bad clock.

As root, in separate watch terminals, run:

```sh
catshark-lpa-mock https://mock-host:8443/ok success
catshark-lpa-dev mock-listen mock-host /tmp/mock.pem
```

Require the mock to print `mock completion verified` and the bridge to print
`ack token=31337`. The mock checks the exact binary response, retained header
and original token before acknowledging. Stop both processes afterward.
Repeat with `/error failure`, `/redirect failure`, an untrusted CA (mode
`failure`), and a mismatched certificate hostname (mode `failure`). Use fresh
processes per test. Modes `wrong-ack` and `no-ack` on `/ok` must make the bridge
exit nonzero, immediately or after the acknowledgement deadline respectively.
This fake service never contacts the real modem or eUICC.

## Profile download and consent (r3; mock gate passed)

The new command must be tested with `mock-download` before any real activation
code is used. No real profile was downloaded during implementation. Do not
interpret the r2 HTTP test results above as proof of r3 provisioning.

The operator runs the real command in an interactive terminal as root:

```sh
catshark-lpa-dev download server.example /path/to/trusted-ca.pem /run/activation-code
# Append a confirmation-code file if required.
```

Code files must be regular files owned by the effective user, with no group or
other permissions (normally root-owned mode 0600 for sudo execution). Symlinks
and nonregular files are rejected. A file contains the code verbatim, optionally
ending in one Unix newline. The CLI does not normalize QR strings. Printable ASCII
inputs are capped at 255 bytes; the reference QMI activation-code limit is
256 bytes including NUL. Codes are never accepted in argv or logged and are
cleared from the CLI's buffers after the add-profile request is sent. The watch
clock must be correct for the real server's TLS certificate.

The CLI reads the initial inventory, sends ADD_PROFILE, and processes HTTPS and
progress callbacks. When the modem requests consent it displays the reported
policy restrictions and asks the operator to type `yes`. Anything else, EOF,
or terminal failure declines. Input queued before the question is discarded.
Unknown policy bits fail closed. Successful consent acknowledgement is not
installation success. The CLI requires an accepted add-profile request,
installation-complete indication, completed HTTP acknowledgements and an
increased final profile count before reporting success. No enable request is
sent. Confirmation-required errors stop without automatically resubmitting.

Ctrl-C/SIGTERM never claims to cancel a download. If consent is awaiting input,
the CLI sends a decline; otherwise it disconnects and reports unknown outcome.
The modem may continue working. Inspect inventory before any retry. The overall
deadline is ten minutes; inventory/consent responses and HTTP acknowledgements
have separate deadlines. The tool does not automatically retry a potentially
consumed activation code or delete partial installation state.

### Mock download gate

Use only the literal synthetic code `mock-activation` in a private file, and
optionally `mock-confirmation` in a second file. Run the fake peer with one of
these modes: `download-success`, `download-deny`, `download-fail`,
`download-no-consent`, `download-progress-first`,
`download-confirmation-required`, or `download-inventory-unchanged`.

```sh
catshark-lpa-mock https://localhost:8443/ok download-success
CATSHARK_LPA_MOCK_CONSENT=yes catshark-lpa-dev mock-download localhost /tmp/mock.pem /run/mock-code
```

The test-only environment decision accepts `yes` or `no`, and is consulted only
by `mock-download`, which can connect only to `CatsharkLpaMock`. It has no effect
on real `download`, which always requires a terminal. Without this environment
setting, mock mode also prompts interactively; use that path to test literal
`yes`, decline and EOF without changing a real profile. Start fresh processes
per case. Mock inventory is zero before ADD and one inactive synthetic profile
after installation. The fake peer rejects any enable/delete/reset request.

The host suite also checks ordering of add/installation responses, explicit
consent, declined/failed consent, wrong and duplicate tokens, failed downloads,
unchanged inventory, invalid progress, policy bits and private code-file input.
On 2026-12-13 Dodo's r3 build passed all twelve isolated on-watch cases:
approval, denial, add rejection, confirmation-required response, operation
without a consent request, installation-before-add-response ordering,
unchanged inventory rejection, optional confirmation-file input, terminal
`yes`, terminal `no`, empty input and terminal EOF. Successful cases exited
zero; refusal exited 3; other rejected cases exited 1. The fake peer checked
the request sequence and synthetic code values and exposed no enable operation.
Together with the 50 passing host tests this verifies the mock gate, including
the actual terminal input path. The real eUICC still reported zero profiles;
rild/oFono remained healthy and /ril_0 stayed present. Temporary inputs, fake
peers, mock servers and SSH forwarding were cleaned up. Intermittent SSH banner
timeouts affected test startup only; those cases were retried before running
the CLI. No real activation code or carrier profile was used. Real modem
download, server compatibility and native consent behavior remain unproven.
